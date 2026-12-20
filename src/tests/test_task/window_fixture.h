// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/api.h>
#include <framework/interfaces/iblock_stream_acknowledgement.h>
#include <framework/interfaces/iblock_stream_reader.h>
#include <framework/interfaces/iblock_stream_schema.h>
#include <framework/interfaces/istream_window.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <thread>

namespace flowsql::test {
// The same six events as the two-partition broker test, plus a filtered event ahead of the watermark.
struct WindowFixture final : IBlockStreamReaderFactory, IWindowSinkFactory {
    using Batch = std::shared_ptr<arrow::RecordBatch>;
    std::atomic<int> polls{0}, fetched{0}, acknowledged{0}, released{0}, idle{0};
    std::atomic<bool> next{false}, writing{false}, resume{false}, cancelled{false}, returned{false};
    bool partial = false, reject = false;
    std::atomic<int> created{0};
    std::vector<Batch> output;
    std::shared_ptr<arrow::Schema> schema = arrow::schema(
        {arrow::field("ts", arrow::int64()), arrow::field("app", arrow::utf8()), arrow::field("ms", arrow::int64())});

    void Reset(bool partial_write) {
        polls = fetched = acknowledged = released = idle = 0;
        next = writing = resume = cancelled = returned = false;
        created = 0;
        partial = partial_write;
        output.clear();
    }

    struct Channel final : IBlockStreamChannel,
                           IBlockStreamSchema,
                           IWindowSourceDefinition,
                           IWindowSource,
                           IBlockStreamAcknowledgement {
        WindowFixture& state;
        Batch current;
        explicit Channel(WindowFixture& fixture) : state(fixture) {}
        const char* Category() override { return "telemetry"; }
        const char* Name() override { return "requests"; }
        const char* Type() override { return ChannelType::kBlockStream; }
        const char* Schema() override { return ""; }
        std::shared_ptr<arrow::Schema> ArrowSchema() const override { return state.schema; }
        bool SupportsPartitionedWindows() const override { return true; }
        int Open() override { return 0; }
        int Close() override { return 0; }
        int Flush() override { return 0; }
        bool IsOpened() const override { return true; }
        bool IsFinished() const override { return state.cancelled; }
        void Cancel() override { state.cancelled = true; }
        int AcquireWindows(const IResultSinkWriter&, WindowBinding* binding) override {
            assert(this == &state.reader);
            binding->partitions = {7, 41};
            binding->ownership = "exclusive";
            return 0;
        }
        int CheckAssignment(const std::string& id) override { return id == "exclusive" ? 0 : ESTALE; }
        BlockPollEvent PollBlock(int) override {
            assert(!current);
            ++state.polls;
            if (state.fetched == 2 || (state.fetched == 1 && !state.next)) {
                ++state.idle;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                return {BlockPollEvent::kTimeout};
            }
            arrow::Int64Builder time, ms;
            arrow::StringBuilder app;
            if (++state.fetched == 1) {
                assert(time.AppendValues({0, 1000, 2000, 299999, 300000, 600000}).ok());
                assert(app.AppendValues({"a", "a", "b", "a", "a", "ignored"}).ok());
                assert(ms.AppendValues(std::vector<int64_t>{10, 20, 0, 0, 7, -1},
                                       std::vector<bool>{true, true, false, false, true, true})
                           .ok());
            } else {
                assert(time.Append(300000).ok() && app.Append("a").ok() && ms.Append(5).ok());
            }
            const auto count = time.length();
            current = arrow::RecordBatch::Make(
                state.schema, count, {time.Finish().ValueOrDie(), app.Finish().ValueOrDie(), ms.Finish().ValueOrDie()});
            return {BlockPollEvent::kData, current};
        }
        int DescribeWindowBatch(WindowBatch* batch) override {
            assert(batch->rows == current);
            arrow::Int32Builder builder;
            if (state.fetched == 1)
                assert(builder.AppendValues({7, 7, 41, 41, 7, 41}).ok());
            else
                assert(builder.Append(41).ok());
            assert(builder.Finish(&batch->partitions).ok());
            return 0;
        }
        int AcknowledgeBlock(const Batch& block) override {
            assert(block == current && state.fetched == state.acknowledged + 1);
            assert(state.fetched == 1 || (!state.partial && state.output.size() == 1));
            ++state.acknowledged;
            return 0;
        }
        int ReleaseBlock(const Batch& block) override {
            assert(block == current);
            current.reset();
            ++state.released;
            return 0;
        }
    } definition{*this}, reader{*this};

    struct Writer final : IResultSinkWriter {
        WindowFixture& state;
        ResultSinkReport report;
        explicit Writer(WindowFixture& fixture) : state(fixture) {}
        int Open(std::shared_ptr<arrow::Schema> schema) override {
            assert(schema->field_names() ==
                   std::vector<std::string>(
                       {"app", "window_start", "window_end", "window_status", "n", "valid_n", "total_ms", "avg_ms"}));
            if (state.reject) return EINVAL;
            report.state = "open";
            return 0;
        }
        int Write(const Batch& batch) override {
            report.input_rows += batch->num_rows();
            state.writing = true;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!state.resume && !state.cancelled && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            assert(state.resume || state.cancelled);
            if (state.cancelled) {
                report.unknown_rows += batch->num_rows();
                return ECANCELED;
            }
            if (state.partial) {
                state.output.push_back(batch->Slice(0, 1));
                ++report.confirmed_rows;
                ++report.unknown_rows;
                return EIO;
            }
            state.output.push_back(batch);
            report.confirmed_rows += batch->num_rows();
            return 0;
        }
        int Finish() override {
            report.state = "finished";
            return 0;
        }
        void Cancel() override { state.cancelled = true; }
        ResultSinkReport Report() const override { return report; }
    };
    int CreateReader(const BlockStreamReaderConfig& config, IBlockStreamChannel** output) override {
        assert(std::string(config.source_category) == "telemetry" && std::string(config.source_name) == "requests");
        ++created;
        *output = &reader;
        return 0;
    }
    void ReleaseReader(IBlockStreamChannel* channel) override {
        assert(channel == &reader && !reader.current);
        returned = true;
    }
    bool SupportsWindowTarget(const std::string& target) override { return target == "events.summary"; }
    int CreateWriter(const ResultSinkContext& context, std::unique_ptr<IResultSinkWriter>* writer) override {
        assert(SupportsWindowTarget(context.target));
        *writer = std::make_unique<Writer>(*this);
        return 0;
    }
};
}  // namespace flowsql::test
