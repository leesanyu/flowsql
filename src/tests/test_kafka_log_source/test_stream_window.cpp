// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/api.h>
#include <framework/core/pipeline.h>
#include <framework/core/sql_parser.h>
#include <framework/interfaces/iblock_stream_schema.h>
#include <rapidjson/document.h>
#include <services/scheduler/scheduler_stream_window.h>
#include <cassert>

using namespace flowsql;
namespace {
struct Input final : IBlockStreamChannel, IBlockStreamAcknowledgement, IBlockStreamSchema, IKafkaWindowSource {
    std::shared_ptr<arrow::Schema> schema = arrow::schema(
        {arrow::field("ts", arrow::int64()), arrow::field("app", arrow::utf8()),
         arrow::field("__kafka_partition", arrow::int32()), arrow::field("__kafka_offset", arrow::int64())});
    int polls = 0, acquire = 0, checks = 0;
    std::vector<std::string> trace;
    std::string fault;
    BlockTransformRunControl* control = nullptr;
    std::vector<std::shared_ptr<arrow::RecordBatch>> batches;
    std::vector<int32_t> partitions{0, 1};
    const char* Category() override { return "kafka"; }
    const char* Name() override { return "requests"; }
    const char* Type() override { return ChannelType::kBlockStream; }
    const char* Schema() override { return ""; }
    std::shared_ptr<arrow::Schema> ArrowSchema() const override { return schema; }
    int Open() override { return 0; }
    int Close() override { return 0; }
    int Flush() override { return 0; }
    bool IsOpened() const override { return true; }
    bool IsFinished() const override { return false; }
    int AcquireWindows(const KafkaWindowTarget& target, KafkaWindowBinding* binding) override {
        assert(target.topic == "results");
        binding->partitions = partitions;
        binding->commit_policy = "after_success";
        return acquire;
    }
    int CheckAssignment() override { return fault == "lost" && ++checks == 2 ? ESTALE : 0; }
    BlockPollEvent PollBlock(int) override {
        auto batch = batches.at(polls++);
        if (polls == 2) control->Request(fault == "cancel");
        return {BlockPollEvent::kData, batch, 0};
    }
    int ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>& batch) override {
        assert(batch == batches.at(polls - 1));
        trace.push_back("release");
        return 0;
    }
    int AcknowledgeBlock(const std::shared_ptr<arrow::RecordBatch>&) override {
        trace.push_back("ack");
        if (polls == 2 && fault == "throw_ack") throw std::runtime_error("commit");
        return polls == 2 && fault == "commit" ? ETIMEDOUT : 0;
    }
    void Cancel() override {}
};
struct Output final : IResultSinkWriter, IKafkaWindowSink {
    bool event = true;
    Input* in = nullptr;
    ResultSinkReport report;
    int opens = 0;
    int WindowTarget(KafkaWindowTarget* target) const override {
        target->topic = "results";
        return event ? 0 : ENOTSUP;
    }
    int Open(std::shared_ptr<arrow::Schema> schema) override {
        ++opens;
        assert(schema->GetFieldIndex("n") >= 0);
        return 0;
    }
    int Write(const std::shared_ptr<arrow::RecordBatch>& batch) override {
        const auto status = batch->GetColumnByName("window_status")->GetScalar(0).ValueOrDie()->ToString();
        in->trace.push_back(status);
        if (in->fault == "throw_write") throw std::runtime_error("publish");
        report.input_rows += batch->num_rows();
        if (in->fault == "partial" || in->fault == "inflight") {
            ++report.confirmed_rows;
            ++report.unknown_rows;
            if (in->fault == "inflight") in->control->Request(true);
            return EIO;
        }
        report.confirmed_rows += batch->num_rows();
        return 0;
    }
    int Finish() override {
        in->trace.push_back("drain");
        return in->fault == "drain" ? EIO : 0;
    }
    void Cancel() override { in->trace.push_back("cancel"); }
    ResultSinkReport Report() const override { return report; }
};
const std::string sql =
    "SELECT app, window_start, window_end, window_status, count(*) AS n FROM kafka.requests GROUP BY app WINDOW "
    "TUMBLING(ts UNIT unix_ms, INTERVAL 5 MINUTE) INTO kafka.results";
}  // namespace
void TestStreamWindow() {
    auto query = SqlParser().Parse(sql).aggregation;
    assert(query && query->streaming);
    BlockTransformRunControl control;
    for (int i = 0; i <= 7; ++i) {
        Input in;
        Output out;
        if (i == 1) in.schema = arrow::schema({arrow::field("packet", arrow::binary())});
        if (i == 2) out.event = false;
        if (i == 3) in.acquire = ELOOP;
        if (i == 4) in.acquire = ESTALE;
        if (i == 5) in.partitions.clear();
        auto q = std::make_shared<AggregateQuery>(*query);
        if (i == 6) q->unit.clear();
        scheduler::StreamWindowExecution run;
        int rc = run.Open(q, &in, &out, i == 0 ? nullptr : &control);
        assert((rc == 0) == (i == 7));
        assert(in.polls == 0);
        if (i == 0) assert(run.code == "ASYNC_EXECUTION_REQUIRED");
        if (i == 3) assert(run.code == "WINDOW_SAME_TOPIC");
        if (i == 7) assert(out.opens == 1 && run.binding.partitions.size() == 2);
    }

    for (std::string fault :
         {"ok", "commit", "drain", "partial", "cancel", "inflight", "lost", "late", "throw_ack", "throw_write"}) {
        Input in;
        Output out;
        BlockTransformRunControl request;
        in.control = &request;
        in.fault = fault;
        out.in = &in;
        arrow::Int64Builder ts, offset;
        arrow::Int32Builder partition;
        arrow::StringBuilder app;
        assert(ts.AppendValues({0, 1000, 300000, 300000, 42}).ok());
        assert(offset.AppendValues({0, 0, 1, 1, 2}).ok());
        assert(partition.AppendValues({0, 1, 0, 1, 0}).ok());
        assert(app.AppendValues({"a", "b", "a", "a", "x"}).ok());
        auto batch = arrow::RecordBatch::Make(in.schema, 5,
                                              {ts.Finish().ValueOrDie(), app.Finish().ValueOrDie(),
                                               partition.Finish().ValueOrDie(), offset.Finish().ValueOrDie()});
        in.batches = {batch->Slice(0, 2), batch->Slice(2, fault == "late" ? 3 : 2)};
        scheduler::StreamWindowExecution run;
        assert(run.Open(query, &in, &out, &request) == 0);
        int rc = run.Run(&in, &out, &request, [&] {
            rapidjson::Document d;
            d.Parse(run.Summary().c_str());
            assert(d.IsObject() && d["partition_count"].GetInt() == 2 && d["max_groups"].GetInt() > 0);
        });
        assert((rc == 0) == (fault == "ok"));
        assert(in.polls == 2 && std::count(in.trace.begin(), in.trace.end(), "release") == 2);
        assert(in.trace.at(0) == "ack" && in.trace.at(1) == "release");
        assert(run.progress.stopped_rows + run.progress.closed_rows == out.report.confirmed_rows);
        if (fault == "ok" || fault == "drain") {
            assert(in.trace ==
                   std::vector<std::string>({"ack", "release", "watermark", "ack", "release", "stopped", "drain"}));
            assert(run.progress.closed_rows == 2 && run.progress.stopped_rows == 1);
            if (rc) assert(run.stage == "sink_finish");
        } else {
            assert(std::count(in.trace.begin(), in.trace.end(), "ack") ==
                   1 + (fault == "commit" || fault == "throw_ack"));
            assert(!run.progress.stopped_rows && !std::count(in.trace.begin(), in.trace.end(), "drain"));
            if (fault == "cancel" || fault == "inflight") assert(rc == ECANCELED && run.stage == "cancel");
            if (fault == "throw_write") assert(run.stage == "sink_deliver");
            if (fault == "commit" || fault == "throw_ack")
                assert(run.stage == "source_ack" && run.code == "WINDOW_COMMIT_UNKNOWN");
            if (fault == "partial" || fault == "inflight")
                assert(run.progress.active_groups == 2 && out.report.unknown_rows == 1);
            if (fault == "lost") assert(run.stage == "source_assignment" && !out.report.input_rows);
            if (fault == "late") assert(run.code == "WINDOW_LATE" && out.report.confirmed_rows == 2);
        }
    }
}
