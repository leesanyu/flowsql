// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <framework/interfaces/iblock_stream_channel_descriptor.h>
#include <framework/interfaces/itask_store.h>
#include <tests/common/packet_family_test_support.h>
#include <common/channel_dataset.hpp>

#include <unistd.h>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <arrow/api.h>
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <framework/interfaces/ioperator_catalog.h>
#include <framework/interfaces/istream_manager.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <common/error_code.h>
#include <framework/core/dataframe.h>
#include <framework/core/dataframe_channel.h>
#include <framework/core/filter_planner.h>
#include <framework/core/packet_codec.h>
#include <framework/core/stream_channel_adapter.h>
#include <framework/interfaces/ibinaddon_host.h>
#include <framework/interfaces/iblock_stream_factory.h>
#include <framework/interfaces/iblock_stream_operator.h>
#include <framework/interfaces/iblock_stream_reader.h>
#include <framework/interfaces/iblock_transform_database_input.h>
#include <framework/interfaces/iblock_transform_execution_policy.h>
#include <framework/interfaces/iblock_transform_operator.h>
#include <framework/interfaces/icapture_block_stream_reader.h>
#include <framework/interfaces/ichannel_registry.h>
#include <framework/interfaces/icheckpoint_recovery.h>
#include <framework/interfaces/icpp_operator_plugin_registry.h>
#include <framework/interfaces/idatabase_channel.h>
#include <framework/interfaces/idatabase_factory.h>
#include <framework/interfaces/idataframe_channel.h>
#include <framework/interfaces/ifilter_domain_resolver.h>
#include <framework/interfaces/iflow_labeling.h>
#include <framework/interfaces/iisolated_run_recovery.h>
#include <framework/interfaces/ioperator.h>
#include <framework/interfaces/ioperator_registry.h>
#include <framework/interfaces/irouter_handle.h>
#include <framework/interfaces/istream_channel.h>
#include <framework/interfaces/istream_factory.h>
#include <framework/interfaces/istream_operator.h>
#include <operators/npm_basic/modules/dns/npm_dns_contract.h>
#include <operators/npm_basic/modules/http1/npm_http1_contract.h>
#include <operators/npm_basic/modules/icmp/npm_icmp_contract.h>
#include <operators/npm_basic/modules/tls/npm_tls_contract.h>
#include <operators/npm_basic/npm_basic_result_consumer.h>
#include <plugins/npi/iprotocol.h>
#include <common/loader.hpp>

using namespace flowsql;

#define ASSERT_TRUE(expr)                                                \
    do {                                                                 \
        if (!(expr)) {                                                   \
            std::printf("[FAIL] %s:%d %s\n", __FILE__, __LINE__, #expr); \
            std::fflush(stdout);                                         \
            assert(false);                                               \
        }                                                                \
    } while (0)

#define ASSERT_EQ(a, b)                                                         \
    do {                                                                        \
        auto _a = (a);                                                          \
        auto _b = (b);                                                          \
        if (!(_a == _b)) {                                                      \
            std::printf("[FAIL] %s:%d %s != %s\n", __FILE__, __LINE__, #a, #b); \
            std::fflush(stdout);                                                \
            assert(false);                                                      \
        }                                                                       \
    } while (0)

class SchedulerE2eProtocol final : public IProtocol {
 public:
    void Concurrency(int32_t number) override {
        if (delegate_) delegate_->Concurrency(number);
    }
    protocol::Protocol Identify(int32_t pipeno, const uint8_t* data, int32_t size,
                                const protocol::Layers* layers) override {
        ++identify_calls;
        return delegate_ ? delegate_->Identify(pipeno, data, size, layers) : protocol::Protocol{};
    }
    int32_t Layer(int32_t pipeno, const uint8_t* data, int32_t size, protocol::Layers* layers) override {
        ++layer_calls;
        if (!data || size <= 0 || !layers) return -1;
        if (delegate_) return delegate_->Layer(pipeno, data, size, layers);
        *layers = {};
        return 0;
    }
    protocol::IDictionary* Dictionary() override { return delegate_ ? delegate_->Dictionary() : nullptr; }

    void SetDelegate(IProtocol* delegate) { delegate_ = delegate; }

    void Reset() {
        layer_calls = 0;
        identify_calls = 0;
    }

    int layer_calls = 0;
    int identify_calls = 0;

 private:
    IProtocol* delegate_ = nullptr;
};

class SchedulerHttp1Matcher final : public IFlowLabelMatcher {
 public:
    flowsql::FlowHttpRequestPlan HttpRequestPlan() const noexcept override { return {}; }
    int CreateHttpRequestMatcher(uint32_t, flowsql::IFlowHttpRequestMatcher**) const override { return ENOTSUP; }

    int ClassifyBatch(const FlowLabelFacts* facts, uint32_t count, uint32_t* labels) const override {
        if (facts == nullptr || labels == nullptr) return EINVAL;
        for (uint32_t index = 0; index < count; ++index) {
            labels[index] = facts[index].destination.port == 80 || facts[index].destination.port == 443 ? 1001 : 0;
        }
        return 0;
    }
    bool FindLabel(uint32_t id, FlowPrimaryLabelView* view) const override {
        if (id != 1001) return false;
        if (view != nullptr) {
            view->label_id = 1001;
            view->name = "http1-e2e";
        }
        return true;
    }
    void Release() noexcept override { delete this; }
};

class SchedulerHttp1Labeling final : public IFlowLabelingProvider {
 public:
    FlowLabelingError RuntimeStatus(FlowLabelingDiagnostic* diagnostic) const override {
        if (diagnostic != nullptr) *diagnostic = {};
        return FlowLabelingError::kNone;
    }
    FlowLabelingError CreateMatcher(const FlowLabelingCompileRequest& request, IFlowLabelMatcher** output,
                                    FlowLabelingDiagnostic* diagnostic) override {
        if (request.snapshot == nullptr || request.snapshot->channel_name != "http1-e2e" ||
            request.snapshot->revision != 1 || output == nullptr) {
            return FlowLabelingError::kInvalidSnapshot;
        }
        *output = new SchedulerHttp1Matcher();
        if (diagnostic != nullptr) *diagnostic = {};
        return FlowLabelingError::kNone;
    }
};

class SchedulerE2eBlockOperator final : public IBlockStreamOperator {
 public:
    std::string Category() override { return "test"; }
    std::string Name() override { return "packet_counter"; }
    std::string Description() override { return "scheduler pcapfile E2E packet counter"; }
    int Configure(const char*, const char*) override { return 0; }
    int Init(const char*) override {
        ++init_calls;
        return 0;
    }
    int OnSchemaReady(std::shared_ptr<arrow::Schema> schema) override {
        ++schema_calls;
        schema_matches_packet = schema && schema->Equals(packet::PacketSchema());
        return schema_matches_packet ? 0 : EINVAL;
    }
    int ProcessBlock(const std::shared_ptr<arrow::RecordBatch>& batch, int64_t) override {
        ++process_calls;
        if (!batch) return EINVAL;
        auto sequence = std::dynamic_pointer_cast<arrow::UInt64Array>(batch->GetColumnByName("sequence"));
        auto raw = std::dynamic_pointer_cast<arrow::BinaryArray>(batch->GetColumnByName("raw_data"));
        if (!sequence || !raw || sequence->length() != batch->num_rows() || raw->length() != batch->num_rows()) {
            return EINVAL;
        }
        rows_seen += batch->num_rows();
        for (int64_t row = 0; row < batch->num_rows(); ++row) {
            sequences.push_back(sequence->Value(row));
            const auto bytes = raw->GetView(row);
            raw_packets.emplace_back(bytes.data(), bytes.size());
        }
        return 0;
    }
    int Flush() override {
        ++flush_calls;
        return 0;
    }
    std::string LastError() override { return "scheduler pcapfile E2E operator failed"; }

    void Reset() {
        init_calls = 0;
        schema_calls = 0;
        process_calls = 0;
        flush_calls = 0;
        rows_seen = 0;
        schema_matches_packet = false;
        sequences.clear();
        raw_packets.clear();
    }

    int init_calls = 0;
    int schema_calls = 0;
    int process_calls = 0;
    int flush_calls = 0;
    int64_t rows_seen = 0;
    bool schema_matches_packet = false;
    std::vector<uint64_t> sequences;
    std::vector<std::string> raw_packets;
};

static std::shared_ptr<arrow::Schema> SchedulerE2eTransformSchema() {
    return arrow::schema({
        arrow::field("sequence", arrow::uint64(), false),
        arrow::field("captured_len", arrow::uint32(), false),
        arrow::field("protocol", arrow::utf8(), false),
    });
}

enum class SchedulerE2eTransformKind {
    kPacketToProtocol,
    kPassthrough,
    kAnyPassthrough,
    kStopOnFirst,
};

struct SchedulerE2eTransformSnapshot {
    int open_calls = 0;
    int process_calls = 0;
    int flush_calls = 0;
    int cancel_calls = 0;
    std::vector<int64_t> input_rows;
    bool input_schema_matched = false;
};

class SchedulerE2eTransformTask final : public IBlockTransformTask {
 public:
    explicit SchedulerE2eTransformTask(SchedulerE2eTransformKind kind) : kind_(kind) {}

    int Open(std::shared_ptr<arrow::Schema> input_schema, std::shared_ptr<arrow::Schema>* output_schema) override {
        ++open_calls;
        if (!input_schema || !output_schema || open_calls != 1) return EINVAL;
        const auto expected = kind_ == SchedulerE2eTransformKind::kPacketToProtocol ? packet::PacketSchema()
                                                                                    : SchedulerE2eTransformSchema();
        input_schema_matched = kind_ == SchedulerE2eTransformKind::kAnyPassthrough ||
                               kind_ == SchedulerE2eTransformKind::kStopOnFirst ||
                               input_schema->Equals(*expected, true);
        if (!input_schema_matched) return EINVAL;
        *output_schema =
            kind_ == SchedulerE2eTransformKind::kAnyPassthrough || kind_ == SchedulerE2eTransformKind::kStopOnFirst
                ? std::move(input_schema)
                : SchedulerE2eTransformSchema();
        return 0;
    }

    int ProcessBlock(const std::shared_ptr<arrow::RecordBatch>& input, int64_t ts_ms,
                     std::vector<BlockTransformOutput>* outputs) override {
        ++process_calls;
        if (!input || !outputs || !outputs->empty()) return -EINVAL;
        input_rows.push_back(input->num_rows());
        if (kind_ != SchedulerE2eTransformKind::kPacketToProtocol) {
            if (kind_ != SchedulerE2eTransformKind::kStopOnFirst) outputs->push_back({input, ts_ms});
            return static_cast<int>(kind_ == SchedulerE2eTransformKind::kStopOnFirst ? BlockTransformStatus::kStop
                                                                                     : BlockTransformStatus::kContinue);
        }

        auto sequence = std::dynamic_pointer_cast<arrow::UInt64Array>(input->GetColumnByName("sequence"));
        auto captured_len = std::dynamic_pointer_cast<arrow::UInt32Array>(input->GetColumnByName("captured_len"));
        if (!sequence || !captured_len || sequence->length() != input->num_rows() ||
            captured_len->length() != input->num_rows()) {
            last_error_ = "packet columns do not match the transform contract";
            return -EINVAL;
        }

        arrow::UInt64Builder sequence_builder;
        arrow::UInt32Builder captured_len_builder;
        arrow::StringBuilder protocol_builder;
        for (int64_t row = 0; row < input->num_rows(); ++row) {
            if (!sequence_builder.Append(sequence->Value(row)).ok() ||
                !captured_len_builder.Append(captured_len->Value(row)).ok() ||
                !protocol_builder.Append(sequence->Value(row) == 0 ? "DROP" : "HTTP").ok()) {
                last_error_ = "failed to build transform output";
                return -EIO;
            }
        }
        std::shared_ptr<arrow::Array> output_sequence;
        std::shared_ptr<arrow::Array> output_captured_len;
        std::shared_ptr<arrow::Array> output_protocol;
        if (!sequence_builder.Finish(&output_sequence).ok() ||
            !captured_len_builder.Finish(&output_captured_len).ok() ||
            !protocol_builder.Finish(&output_protocol).ok()) {
            last_error_ = "failed to finish transform output";
            return -EIO;
        }
        outputs->push_back({arrow::RecordBatch::Make(SchedulerE2eTransformSchema(), input->num_rows(),
                                                     {output_sequence, output_captured_len, output_protocol}),
                            ts_ms});
        return static_cast<int>(BlockTransformStatus::kContinue);
    }

    int Flush(std::vector<BlockTransformOutput>* outputs) override {
        ++flush_calls;
        return outputs && outputs->empty() ? 0 : EINVAL;
    }

    void Cancel() override { ++cancel_calls; }
    std::string LastError() const override { return last_error_; }

    int open_calls = 0;
    int process_calls = 0;
    int flush_calls = 0;
    int cancel_calls = 0;
    std::vector<int64_t> input_rows;
    bool input_schema_matched = false;

 private:
    SchedulerE2eTransformKind kind_;
    std::string last_error_;
};

class SchedulerE2eTransformProvider final : public IBlockTransformOperator {
 public:
    SchedulerE2eTransformProvider(std::string name, SchedulerE2eTransformKind kind)
        : name_(std::move(name)), kind_(kind) {}

    std::string Category() const override { return "test"; }
    std::string Name() const override { return name_; }
    std::string Description() const override { return "scheduler cross-module E2E transform"; }

    int CreateTask(const BlockTransformTaskConfig& config, IBlockTransformTask** task) override {
        ++create_calls;
        if (!task || !config.task_id || !config.with_params_json || !config.pushed_filter_plan_json ||
            config.contract_version != kBlockTransformContractVersion) {
            return EINVAL;
        }
        task_ids.emplace_back(config.task_id);
        with_params.emplace_back(config.with_params_json);
        pushed_plans.emplace_back(config.pushed_filter_plan_json);
        *task = new SchedulerE2eTransformTask(kind_);
        ++live_tasks;
        return 0;
    }

    void ReleaseTask(IBlockTransformTask* task) override {
        auto* concrete = dynamic_cast<SchedulerE2eTransformTask*>(task);
        ASSERT_TRUE(concrete != nullptr);
        SchedulerE2eTransformSnapshot snapshot;
        snapshot.open_calls = concrete->open_calls;
        snapshot.process_calls = concrete->process_calls;
        snapshot.flush_calls = concrete->flush_calls;
        snapshot.cancel_calls = concrete->cancel_calls;
        snapshot.input_rows = concrete->input_rows;
        snapshot.input_schema_matched = concrete->input_schema_matched;
        released.push_back(std::move(snapshot));
        delete concrete;
        ++release_calls;
        --live_tasks;
    }

    void Reset() {
        create_calls = 0;
        release_calls = 0;
        live_tasks = 0;
        task_ids.clear();
        with_params.clear();
        pushed_plans.clear();
        released.clear();
    }

    int create_calls = 0;
    int release_calls = 0;
    int live_tasks = 0;
    std::vector<std::string> task_ids;
    std::vector<std::string> with_params;
    std::vector<std::string> pushed_plans;
    std::vector<SchedulerE2eTransformSnapshot> released;

 private:
    std::string name_;
    SchedulerE2eTransformKind kind_;
};

struct SchedulerE2eManagedTrace {
    int bind_calls = 0;
    int open_calls = 0;
    int process_calls = 0;
    int flush_calls = 0;
    int release_calls = 0;
    int64_t input_rows = 0;
    bool channel_alive_at_release = false;
    int database_release_rc = 0;
    std::string target;
};

class SchedulerE2eManagedTask final : public IBlockTransformTask, public IBlockTransformManagedSinkTask {
 public:
    SchedulerE2eManagedTask(SchedulerE2eManagedTrace* trace, bool selected) : trace_(trace), selected_(selected) {}

    int BindManagedSink(const BlockTransformManagedSinkBinding& binding) override {
        if (trace_->bind_calls++ != 0 || trace_->open_calls != 0 ||
            binding.contract_version != kBlockTransformManagedSinkContractVersion ||
            binding.struct_size != sizeof(binding) || !binding.sink_channel || !binding.target || !binding.relation ||
            binding.relation[0] != '\0') {
            return EINVAL;
        }
        channel_ = dynamic_cast<IDatabaseChannel*>(binding.sink_channel);
        if (!channel_ || !channel_->IsOpened() || !channel_->IsConnected()) return EINVAL;
        trace_->target = binding.target;
        return 0;
    }

    std::string ManagedSinkResultJson() const override {
        return R"({"run_id":"probe-run","rows_written":)" + std::to_string(2 * trace_->input_rows) + "}";
    }

    int Open(std::shared_ptr<arrow::Schema> input_schema, std::shared_ptr<arrow::Schema>* output_schema) override {
        if (trace_->bind_calls != 1 || !channel_ || !channel_->IsConnected() || !input_schema || !output_schema) {
            return EINVAL;
        }
        ++trace_->open_calls;
        *output_schema = selected_ ? input_schema : arrow::schema({});
        return 0;
    }

    int ProcessBlock(const std::shared_ptr<arrow::RecordBatch>& input, int64_t ts_ms,
                     std::vector<BlockTransformOutput>* outputs) override {
        if (!input || !outputs || !outputs->empty() || !channel_->IsConnected()) return -EINVAL;
        ++trace_->process_calls;
        trace_->input_rows += input->num_rows();
        for (const auto* field : {"sequence", "captured_len"}) {
            auto values = input->GetColumnByName(field);
            for (int64_t i = 0; i < values->length(); ++i) {
                auto sql = std::string("INSERT INTO probe_") + field + " VALUES (" +
                           values->GetScalar(i).ValueOrDie()->ToString() + ")";
                ASSERT_EQ(channel_->ExecuteSql(sql.c_str()), 0);
            }
        }
        if (selected_) outputs->push_back({input, ts_ms});
        return static_cast<int>(BlockTransformStatus::kContinue);
    }

    int Flush(std::vector<BlockTransformOutput>* outputs) override {
        if (!outputs || !outputs->empty() || !channel_->IsConnected()) return EINVAL;
        ++trace_->flush_calls;
        return 0;
    }

    void Cancel() override {}
    std::string LastError() const override { return "managed probe failed"; }
    bool ChannelAlive() const { return channel_ && channel_->IsConnected(); }

 private:
    SchedulerE2eManagedTrace* trace_;
    bool selected_;
    IDatabaseChannel* channel_ = nullptr;
};

class SchedulerE2eManagedProvider final : public IBlockTransformOperator,
                                          public IBlockTransformExecutionPolicyProvider {
 public:
    explicit SchedulerE2eManagedProvider(SchedulerE2eManagedTrace* trace) : trace_(trace) {}
    void SetDatabaseFactory(IDatabaseFactory* factory) { factory_ = factory; }
    std::string Category() const override { return "test"; }
    std::string Name() const override { return "managed_probe"; }
    std::string Description() const override { return "managed sink lifecycle probe"; }
    int DescribeExecution(const BlockTransformExecutionRequest& request,
                          BlockTransformExecutionPolicy* output) const override {
        if (std::string(request.exact_source) != "pcapfile.managed_probe_source" &&
            std::string(request.exact_source) != "capturetest.live")
            return EINVAL;
        dataset::Json params;
        params.Parse(request.with_params_json);
        output->requires_managed = true;
        if (!params.HasMember("report")) return 0;
        const auto report = dataset::Get(params, "report");
        if (report != "packets" && report != "fixed") return EINVAL;
        output->foreground_schema = packet::PacketSchema();
        output->allow_projection = report == "packets";
        output->allow_filter = true;
        return 0;
    }
    int CreateTask(const BlockTransformTaskConfig& config, IBlockTransformTask** task) override {
        ASSERT_EQ(std::string(config.pushed_filter_plan_json), R"({"version":1,"root":null})");
        if (!task) return EINVAL;
        dataset::Json params;
        params.Parse(config.with_params_json);
        *task = new SchedulerE2eManagedTask(trace_, params.HasMember("report"));
        return 0;
    }
    void ReleaseTask(IBlockTransformTask* task) override {
        auto* probe = dynamic_cast<SchedulerE2eManagedTask*>(task);
        ASSERT_TRUE(probe != nullptr);
        trace_->channel_alive_at_release = probe->ChannelAlive();
        ASSERT_TRUE(factory_ != nullptr);
        trace_->database_release_rc = factory_->Release("sqlite", "local");
        ++trace_->release_calls;
        delete probe;
    }

 private:
    SchedulerE2eManagedTrace* trace_;
    IDatabaseFactory* factory_ = nullptr;
};

struct DatabaseInputGate {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false;
    bool cancelled = false;
};
struct DatabaseInputTrace {
    std::shared_ptr<DatabaseInputGate> gate;
    int failure = 0;
    int created = 0;
    int input_released = 0;
    int task_released = 0;
    int processed = 0;
    int progress_accepted = 0;
    int flushed = 0;
    bool alive = false;
};
class DatabaseInputProbe final : public IBlockTransformTask,
                                 public IBlockTransformTimeDrivenTask,
                                 public IBlockTransformDatabaseInputTask,
                                 public IBlockStreamChannel,
                                 public IBlockStreamInputProgress,
                                 public IBlockTransformInputProgressTask {
 public:
    explicit DatabaseInputProbe(DatabaseInputTrace* trace) : trace_(trace) {}
    int CreateDatabaseInput(const BlockDatabaseInputBinding& binding, BlockDatabaseInput* output) override {
        ASSERT_TRUE(ValidBlockDatabaseInputBinding(binding));
        ASSERT_EQ(std::string(binding.exact_source), "sqlite.local");
        ASSERT_TRUE(!created_);
        ++trace_->created;
        if (trace_->failure == 1) return EIO;
        if (trace_->failure == 13) {
            auto gate = trace_->gate;
            std::unique_lock<std::mutex> lock(gate->mutex);
            gate->entered = true;
            gate->cv.notify_all();
            ASSERT_TRUE(gate->cv.wait_for(lock, std::chrono::seconds(3), [&] { return gate->cancelled; }));
            return ECANCELED;
        }
        source_ = binding.source;
        created_ = true;
        schema_ = arrow::schema({arrow::field("database_value", arrow::int64(), false)});
        output->input = this;
        output->schema = schema_;
        return 0;
    }
    void ReleaseDatabaseInput(IBlockStreamChannel* input) override {
        ASSERT_TRUE(created_ && input == static_cast<IBlockStreamChannel*>(this));
        ++trace_->input_released;
        created_ = false;
        schema_.reset();
        source_.reset();
    }
    int Open(std::shared_ptr<arrow::Schema> input, std::shared_ptr<arrow::Schema>* output) override {
        ASSERT_TRUE(created_ && source_ && source_->IsConnected());
        ASSERT_TRUE(input && input->Equals(*schema_));
        if (trace_->failure == 2) return EIO;
        *output = input;
        return 0;
    }
    int ProcessBlock(const std::shared_ptr<arrow::RecordBatch>& input, int64_t ts,
                     std::vector<BlockTransformOutput>* outputs) override {
        ++trace_->processed;
        ASSERT_EQ(input->num_rows(), trace_->failure == 9 ? 0 : 1);
        ASSERT_TRUE(input->schema()->Equals(*schema_));
        if (trace_->failure == 3) return -EIO;
        outputs->push_back({input, ts});
        return static_cast<int>(trace_->failure == 5 ? BlockTransformStatus::kStop : BlockTransformStatus::kContinue);
    }
    int Flush(std::vector<BlockTransformOutput>*) override {
        ++trace_->flushed;
        return trace_->failure == 4 ? EIO : 0;
    }
    int ReadInputProgress(BlockInputProgress* progress) const override {
        ASSERT_TRUE(released_);
        if (trace_->failure == 6) return EIO;
        if (trace_->failure == 11) throw std::runtime_error("progress read failure");
        progress->datasets = {{"probe", "epoch", "position", 1}};
        return 0;
    }
    int AcceptInputProgress(const BlockInputProgress& progress) override {
        ASSERT_TRUE(released_ && trace_->processed == 1 && progress.datasets.size() == 1);
        ASSERT_EQ(progress.datasets[0].committed_position, "position");
        ++trace_->progress_accepted;
        if (trace_->failure == 12) throw std::runtime_error("progress accept failure");
        return trace_->failure == 7 ? EIO : 0;
    }
    void Cancel() override {
        cancelled_ = true;
        if (trace_->gate) {
            std::lock_guard<std::mutex> lock(trace_->gate->mutex);
            trace_->gate->cancelled = true;
            trace_->gate->cv.notify_all();
        }
    }
    std::string LastError() const override { return "database input probe"; }
    int GetTimeDriveState(BlockTransformTimeDriveState* state) override {
        state->armed = 0;
        return 0;
    }
    int OnTime(const BlockTransformTimeEvent&, std::vector<BlockTransformOutput>*) override { return 0; }
    const char* Category() override { return "test"; }
    const char* Name() override { return "db_input"; }
    const char* Type() override { return ChannelType::kBlockStream; }
    const char* Schema() override { return "[]"; }
    int Open() override { return 0; }
    int Close() override { return 0; }
    bool IsOpened() const override { return true; }
    int Flush() override { return 0; }
    BlockPollEvent PollBlock(int) override {
        if (cancelled_) return {BlockPollEvent::kCancelled};
        if (trace_->failure == 10 && !timeout_sent_) {
            timeout_sent_ = true;
            return {BlockPollEvent::kTimeout};
        }
        if (sent_) return {BlockPollEvent::kEof};
        sent_ = true;
        if (trace_->failure == 9) {
            auto empty = arrow::RecordBatch::MakeEmpty(schema_);
            ASSERT_TRUE(empty.ok());
            return {BlockPollEvent::kData, *empty};
        }
        arrow::Int64Builder b;
        ASSERT_TRUE(b.Append(42).ok());
        auto array = b.Finish();
        ASSERT_TRUE(array.ok());
        return {BlockPollEvent::kData, arrow::RecordBatch::Make(schema_, 1, {*array})};
    }
    int ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>&) override {
        released_ = true;
        return trace_->failure == 8 ? EIO : 0;
    }
    bool IsFinished() const override { return sent_ || cancelled_; }
    bool Released() const { return !created_ && !source_ && !schema_; }

 private:
    DatabaseInputTrace* trace_;
    std::shared_ptr<IDatabaseChannel> source_;
    std::shared_ptr<arrow::Schema> schema_;
    bool created_ = false;
    bool sent_ = false;
    bool released_ = false;
    bool timeout_sent_ = false;
    bool cancelled_ = false;
};
class DatabaseInputProvider final : public IBlockTransformOperator,
                                    public IBlockTransformExecutionPolicyProvider,
                                    public ICheckpointRecovery {
 public:
    DatabaseInputTrace trace;
    int InspectCheckpoint(const char*, const char*, std::shared_ptr<IDatabaseChannel> source, IDatabaseChannel* target,
                          CheckpointRecovery* recovery) override {
        if (!source || !target || recovery->config_hash != "verified" || recovery->generation > 12) return EINVAL;
        recovery->generation = 12;
        return 0;
    }
    int DescribeExecution(const BlockTransformExecutionRequest& request,
                          BlockTransformExecutionPolicy* output) const override {
        ASSERT_EQ(std::string(request.exact_source), "sqlite.local");
        ASSERT_TRUE(!request.continuous_input);
        rapidjson::Document config;
        config.Parse(request.with_params_json);
        if (config.HasParseError() || !config.IsObject()) return EINVAL;
        output->continuous =
            config.HasMember("mode") && config["mode"].IsString() && std::string(config["mode"].GetString()) == "poll";
        output->requires_async = output->continuous || (config.HasMember("mode") &&
                                                        std::string(config["mode"].GetString()) == "finite_async");
        return 0;
    }
    std::string Category() const override { return "test"; }
    std::string Name() const override { return "database_input"; }
    std::string Description() const override { return "database input same-task fixture"; }
    int CreateTask(const BlockTransformTaskConfig&, IBlockTransformTask** task) override {
        *task = new DatabaseInputProbe(&trace);
        return 0;
    }
    void ReleaseTask(IBlockTransformTask* task) override {
        auto* p = dynamic_cast<DatabaseInputProbe*>(task);
        ASSERT_TRUE(p && p->Released());
        ++trace.task_released;
        delete p;
    }
};

static void AppendPcapLe16(std::vector<uint8_t>* bytes, uint16_t value) {
    bytes->push_back(static_cast<uint8_t>(value));
    bytes->push_back(static_cast<uint8_t>(value >> 8));
}

static void AppendPcapLe32(std::vector<uint8_t>* bytes, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        bytes->push_back(static_cast<uint8_t>(value >> shift));
    }
}

static void AppendPcapLe64(std::vector<uint8_t>* bytes, uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        bytes->push_back(static_cast<uint8_t>(value >> shift));
    }
}

struct SchedulerE2eCaptureRecord {
    uint32_t seconds = 0;
    uint32_t fraction = 0;
    std::vector<uint8_t> packet;
};

static std::vector<uint8_t> MakeSchedulerE2eClassicCapture(bool nanosecond,
                                                           const std::vector<SchedulerE2eCaptureRecord>& records) {
    std::vector<uint8_t> bytes =
        nanosecond ? std::vector<uint8_t>{0x4d, 0x3c, 0xb2, 0xa1} : std::vector<uint8_t>{0xd4, 0xc3, 0xb2, 0xa1};
    AppendPcapLe16(&bytes, 2);
    AppendPcapLe16(&bytes, 4);
    AppendPcapLe32(&bytes, 0);
    AppendPcapLe32(&bytes, 0);
    AppendPcapLe32(&bytes, 65535);
    AppendPcapLe32(&bytes, 1);
    for (const auto& record : records) {
        AppendPcapLe32(&bytes, record.seconds);
        AppendPcapLe32(&bytes, record.fraction);
        AppendPcapLe32(&bytes, static_cast<uint32_t>(record.packet.size()));
        AppendPcapLe32(&bytes, static_cast<uint32_t>(record.packet.size()));
        bytes.insert(bytes.end(), record.packet.begin(), record.packet.end());
    }
    return bytes;
}

static void AppendSchedulerE2ePcapngBlock(std::vector<uint8_t>* bytes, uint32_t type,
                                          const std::vector<uint8_t>& body) {
    const uint32_t total = static_cast<uint32_t>(body.size() + 12);
    AppendPcapLe32(bytes, type);
    AppendPcapLe32(bytes, total);
    bytes->insert(bytes->end(), body.begin(), body.end());
    AppendPcapLe32(bytes, total);
}

static std::vector<uint8_t> MakeSchedulerE2ePcapngCapture(
    uint8_t decimal_resolution, int64_t timestamp_offset_seconds,
    const std::vector<std::pair<uint64_t, std::vector<uint8_t>>>& records) {
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> section;
    AppendPcapLe32(&section, 0x1a2b3c4d);
    AppendPcapLe16(&section, 1);
    AppendPcapLe16(&section, 0);
    AppendPcapLe64(&section, std::numeric_limits<uint64_t>::max());
    AppendSchedulerE2ePcapngBlock(&bytes, 0x0a0d0d0a, section);

    std::vector<uint8_t> interface_body;
    AppendPcapLe16(&interface_body, 1);
    AppendPcapLe16(&interface_body, 0);
    AppendPcapLe32(&interface_body, 65535);
    AppendPcapLe16(&interface_body, 9);
    AppendPcapLe16(&interface_body, 1);
    interface_body.push_back(decimal_resolution);
    interface_body.insert(interface_body.end(), 3, 0);
    AppendPcapLe16(&interface_body, 14);
    AppendPcapLe16(&interface_body, 8);
    AppendPcapLe64(&interface_body, static_cast<uint64_t>(timestamp_offset_seconds));
    AppendPcapLe16(&interface_body, 0);
    AppendPcapLe16(&interface_body, 0);
    AppendSchedulerE2ePcapngBlock(&bytes, 1, interface_body);

    for (const auto& record : records) {
        std::vector<uint8_t> enhanced_packet;
        AppendPcapLe32(&enhanced_packet, 0);
        AppendPcapLe32(&enhanced_packet, static_cast<uint32_t>(record.first >> 32));
        AppendPcapLe32(&enhanced_packet, static_cast<uint32_t>(record.first));
        AppendPcapLe32(&enhanced_packet, static_cast<uint32_t>(record.second.size()));
        AppendPcapLe32(&enhanced_packet, static_cast<uint32_t>(record.second.size()));
        enhanced_packet.insert(enhanced_packet.end(), record.second.begin(), record.second.end());
        while ((enhanced_packet.size() & 3u) != 0) enhanced_packet.push_back(0);
        AppendSchedulerE2ePcapngBlock(&bytes, 6, enhanced_packet);
    }
    return bytes;
}

static std::vector<uint8_t> MakeSchedulerE2ePcap(bool truncate_last_packet) {
    std::vector<uint8_t> bytes = {0xd4, 0xc3, 0xb2, 0xa1};
    AppendPcapLe16(&bytes, 2);
    AppendPcapLe16(&bytes, 4);
    AppendPcapLe32(&bytes, 0);
    AppendPcapLe32(&bytes, 0);
    AppendPcapLe32(&bytes, 65535);
    AppendPcapLe32(&bytes, 1);
    const auto append_record = [&](uint32_t seconds, const std::vector<uint8_t>& packet) {
        AppendPcapLe32(&bytes, seconds);
        AppendPcapLe32(&bytes, 0);
        AppendPcapLe32(&bytes, 4);
        AppendPcapLe32(&bytes, 4);
        bytes.insert(bytes.end(), packet.begin(), packet.end());
    };
    append_record(1, {1, 2, 3, 4});
    append_record(2, truncate_last_packet ? std::vector<uint8_t>{5} : std::vector<uint8_t>{5, 6, 7, 8});
    return bytes;
}

static std::vector<uint8_t> MakeSchedulerE2eTcpRstPacket() {
    return {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0x08, 0x00, 0x45, 0x00, 0x00, 0x28,
        0x00, 0x00, 0x00, 0x00, 0x40, 0x06, 0x00, 0x00, 0xc0, 0x00, 0x02, 0x01, 0xc6, 0x33, 0x64, 0x02, 0xa0, 0x28,
        0x01, 0xbb, 0x00, 0x00, 0x00, 0x68, 0x00, 0x00, 0x00, 0x00, 0x50, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
}

static std::vector<uint8_t> MakeSchedulerE2eHttp1Packet(bool from_server, uint8_t flags, uint32_t sequence,
                                                        uint32_t acknowledgement, const std::string& payload,
                                                        uint16_t server_port = 80) {
    std::vector<uint8_t> packet = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0x08, 0x00, 0x45, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x40, 0x06, 0x00, 0x00, 0xc0, 0x00, 0x02, 0x01, 0xc6, 0x33, 0x64, 0x02, 0xaf, 0xc8,
        0x00, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const uint16_t ip_length = static_cast<uint16_t>(40 + payload.size());
    packet[16] = static_cast<uint8_t>(ip_length >> 8);
    packet[17] = static_cast<uint8_t>(ip_length);
    packet[36] = static_cast<uint8_t>(server_port >> 8);
    packet[37] = static_cast<uint8_t>(server_port);
    if (from_server) {
        for (size_t index = 0; index < 4; ++index) std::swap(packet[26 + index], packet[30 + index]);
        std::swap(packet[34], packet[36]);
        std::swap(packet[35], packet[37]);
    }
    for (int index = 0; index < 4; ++index) {
        packet[38 + index] = static_cast<uint8_t>(sequence >> (24 - 8 * index));
        packet[42 + index] = static_cast<uint8_t>(acknowledgement >> (24 - 8 * index));
    }
    packet[47] = flags;
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

static std::vector<uint8_t> MakeSchedulerE2eHttp1Capture() {
    const std::string request = "GET /health HTTP/1.1\r\nHost: example.test\r\n\r\n";
    const std::string response = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
    return MakeSchedulerE2eClassicCapture(
        false, {{1, 0, MakeSchedulerE2eHttp1Packet(false, 0x02, 100, 0, "")},
                {1, 100, MakeSchedulerE2eHttp1Packet(true, 0x12, 200, 101, "")},
                {1, 200, MakeSchedulerE2eHttp1Packet(false, 0x10, 101, 201, "")},
                {1, 300, MakeSchedulerE2eHttp1Packet(false, 0x18, 101, 201, request)},
                {1, 400, MakeSchedulerE2eHttp1Packet(true, 0x18, 201, 101 + request.size(), response)}});
}

static void AppendSchedulerTlsU16(std::string* bytes, uint16_t value) {
    bytes->push_back(static_cast<char>(value >> 8));
    bytes->push_back(static_cast<char>(value));
}

static std::string MakeSchedulerE2eTlsHello(bool server) {
    std::string body("\x03\x03", 2);
    body.append(32, server ? 's' : 'c');
    body.push_back(0);  // session_id length
    if (server) {
        AppendSchedulerTlsU16(&body, 0x1301);
        body.push_back(0);  // compression
        body.append("\x00\x06\x00\x2b\x00\x02\x03\x04", 8);
    } else {
        AppendSchedulerTlsU16(&body, 2);
        AppendSchedulerTlsU16(&body, 0x1301);
        body.append("\x01\x00", 2);  // compression vector
        body.append("\x00\x07\x00\x2b\x00\x03\x02\x03\x04", 9);
    }
    std::string message;
    message.push_back(server ? 2 : 1);
    message.push_back(0);
    AppendSchedulerTlsU16(&message, static_cast<uint16_t>(body.size()));
    message += body;
    std::string record("\x16\x03\x03", 3);
    AppendSchedulerTlsU16(&record, static_cast<uint16_t>(message.size()));
    record += message;
    return record;
}

static std::vector<uint8_t> MakeSchedulerE2eTlsCapture() {
    const auto client = MakeSchedulerE2eTlsHello(false);
    const auto server = MakeSchedulerE2eTlsHello(true);
    return MakeSchedulerE2eClassicCapture(
        false, {{1, 0, MakeSchedulerE2eHttp1Packet(false, 0x02, 100, 0, "", 443)},
                {1, 100, MakeSchedulerE2eHttp1Packet(true, 0x12, 200, 101, "", 443)},
                {1, 200, MakeSchedulerE2eHttp1Packet(false, 0x10, 101, 201, "", 443)},
                {1, 300, MakeSchedulerE2eHttp1Packet(false, 0x18, 101, 201, client, 443)},
                {1, 400, MakeSchedulerE2eHttp1Packet(true, 0x18, 201, 101 + client.size(), server, 443)}});
}

static std::vector<uint8_t> MakeSchedulerE2eIcmpPacket(bool reply) {
    std::vector<uint8_t> packet = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0x08, 0x00,
        0x45, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x40, 0x01, 0x00, 0x00, 0xc0, 0x00,
        0x02, 0x01, 0xc6, 0x33, 0x64, 0x02, 0x08, 0x00, 0x00, 0x00, 0x12, 0x34, 0x00, 0x09,
    };
    if (reply) {
        packet[34] = 0;
        for (size_t index = 0; index < 4; ++index) std::swap(packet[26 + index], packet[30 + index]);
    }
    return packet;
}

static std::vector<uint8_t> MakeSchedulerE2eIcmpCapture() {
    return MakeSchedulerE2eClassicCapture(
        false, {{1, 100, MakeSchedulerE2eIcmpPacket(false)}, {1, 200, MakeSchedulerE2eIcmpPacket(true)}});
}

class SchedulerCaptureFixture final : public IBlockStreamFactory,
                                      public IBlockStreamReaderFactory,
                                      public IBlockStreamChannelDescriptor {
 public:
    enum class Mode { kNormal, kSourceError, kCancelled, kReleaseError, kInvalidPacket };
    void DescribeChannelTypes(std::function<void(const BlockStreamChannelTypeDescriptor&)> callback) const override {
        BlockStreamChannelTypeDescriptor descriptor;
        descriptor.channel_type = "capturetest";
        descriptor.is_finite = false;
        callback(descriptor);
    }

    class Source final : public IBlockStreamChannel {
     public:
        const char* Category() override { return "capturetest"; }
        const char* Name() override { return "live"; }
        const char* Type() override { return ChannelType::kBlockStream; }
        const char* Schema() override { return "packet"; }
        int Open() override { return 0; }
        int Close() override { return 0; }
        bool IsOpened() const override { return true; }
        int Flush() override { return 0; }
        BlockPollEvent PollBlock(int) override { return {BlockPollEvent::kError, nullptr, EINVAL}; }
        int ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>&) override { return EINVAL; }
        void Cancel() override {}
        bool IsFinished() const override { return false; }
    };

    class Reader final : public ICaptureBlockStreamReader {
     public:
        Reader(SchedulerCaptureFixture* fixture, uint64_t generation) : fixture_(fixture), generation_(generation) {
            auto bytes = std::make_shared<std::vector<uint8_t>>(MakeSchedulerE2eHttp1Packet(false, 0x10, 100, 0, ""));
            flowsql::testing::PacketRecord record;
            record.meta.timestamp_ns = 1'000'000'000;
            record.meta.captured_len = static_cast<uint32_t>(bytes->size());
            record.meta.wire_len = record.meta.captured_len;
            record.meta.link_type = 1;
            record.meta.source_id = 7;
            record.meta.sequence = 1;
            record.raw_data.owner = bytes;
            record.raw_data.data = bytes->data();
            record.raw_data.size = record.meta.captured_len;
            record.layer.status = packet::LayerStatus::kDecoded;
            record.layer.layer_count = 2;
            record.layer.layers[0] = {static_cast<uint16_t>(eLayer::IPv4), 14};
            record.layer.layers[1] = {static_cast<uint16_t>(eLayer::TCP), 34};
            record.layer.network_layer_index = 0;
            record.layer.transport_layer_index = 1;
            record.layer.payload_offset = 54;
            packet::IPv4Address src;
            packet::IPv4Address dst;
            std::memcpy(src.bytes, bytes->data() + 26, 4);
            std::memcpy(dst.bytes, bytes->data() + 30, 4);
            record.layer.SetEndpoints(src, dst);
            record.layer.transport_protocol = 6;
            record.layer.src_port = 45000;
            record.layer.dst_port = 80;
            record.layer.ports_valid = 1;
            if (fixture_->mode == Mode::kInvalidPacket) record.layer.status = packet::LayerStatus::kNotDecoded;
            std::vector<flowsql::testing::PacketRecord> records;
            const auto times =
                fixture_->timeline.empty() ? std::vector<int64_t>{record.meta.timestamp_ns} : fixture_->timeline;
            for (size_t index = 0; index < times.size(); ++index) {
                record.meta.timestamp_ns = times[index];
                record.meta.sequence = index + 1;
                if (fixture_->control_tail && index + 1 == times.size()) {
                    auto control = std::make_shared<std::vector<uint8_t>>(MakeSchedulerE2eIcmpPacket(false));
                    record.meta.captured_len = static_cast<uint32_t>(control->size());
                    record.meta.wire_len = record.meta.captured_len;
                    record.raw_data.owner = control;
                    record.raw_data.data = control->data();
                    record.raw_data.size = control->size();
                    record.layer.layer_count = 1;
                    record.layer.transport_layer_index = packet::kNoLayerIndex;
                    record.layer.transport_protocol = 1;
                    record.layer.ports_valid = 0;
                    record.layer.src_port = record.layer.dst_port = 0;
                    record.layer.payload_offset = 34;
                    std::memcpy(src.bytes, control->data() + 26, 4);
                    std::memcpy(dst.bytes, control->data() + 30, 4);
                    record.layer.SetEndpoints(src, dst);
                }
                records.push_back(record);
                if (records.size() == fixture_->batch_size || index + 1 == times.size()) {
                    std::shared_ptr<arrow::RecordBatch> batch;
                    ASSERT_EQ(flowsql::testing::EncodePacketBatch(records, &batch), packet::PacketBatchError::kNone);
                    batches_.push_back(batch);
                    batch_times_.push_back(times[index]);
                    records.clear();
                }
            }
            batch_ = batches_.front();
        }
        const char* Category() override { return "capturetest"; }
        const char* Name() override { return "live"; }
        const char* Type() override { return ChannelType::kBlockStream; }
        const char* Schema() override { return "packet"; }
        int Open() override { return 0; }
        int Close() override { return 0; }
        bool IsOpened() const override { return true; }
        int Flush() override { return 0; }
        BlockPollEvent PollBlock(int) override { return {BlockPollEvent::kError, nullptr, EINVAL}; }
        int ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>& block) override {
            if (block != batch_ || released_) return EINVAL;
            released_ = true;
            ++fixture_->release_blocks;
            if (fixture_->hold_last_release && step_ == batches_.size()) {
                // Facts and current outputs are accepted before release; hold the batch until Stop/Cancel.
                std::unique_lock<std::mutex> lock(wait_mutex_);
                ASSERT_TRUE(wait_cv_.wait_for(lock, std::chrono::seconds(5), [this] { return cancelled_.load(); }));
            }
            return fixture_->mode == Mode::kReleaseError ? EIO : 0;
        }
        void Cancel() override {
            std::lock_guard<std::mutex> lock(wait_mutex_);
            cancelled_ = true;
            wait_cv_.notify_all();
        }
        bool IsFinished() const override { return !fixture_->endless && step_ > batches_.size() + 2; }
        int DescribeSources(CaptureSourceSet* sources) const override {
            if (!sources) return EINVAL;
            CaptureQueueIdentity identity;
            identity.source_name = "capturetest.live";
            identity.source_id = 7;
            identity.observation_domain_id = 77;
            identity.generation = generation_;
            identity.link_type = 1;
            sources->inputs = {identity};
            sources->limits.max_packets_per_batch = fixture_->batch_size;
            sources->limits.max_bytes_per_batch = 4096;
            sources->limits.max_wait_ms = 100;
            sources->limits.max_outstanding_batches = 1;
            return 0;
        }
        CapturePollEvent PollCapture(int) override {
            if (step_ == 0) ++fixture_->ready_readers;
            ++fixture_->poll_capture_calls;
            CapturePollEvent event;
            if (cancelled_) {
                event.block.kind = BlockPollEvent::kCancelled;
            } else if (step_ == 0 && fixture_->mode == Mode::kSourceError) {
                event.block = {BlockPollEvent::kError, nullptr, EIO};
            } else if (step_ == 0 && fixture_->mode == Mode::kCancelled) {
                event.block.kind = BlockPollEvent::kCancelled;
            } else if (step_ < batches_.size()) {
                batch_ = batches_[step_];
                released_ = false;
                event.block = {BlockPollEvent::kData, batch_, 0};
                event.progress.resize(1);
                event.progress[0] = MakeFact(step_ + 1, true, false);
                event.progress[0].capture_time_ns = batch_times_[step_];
            } else if (step_ == batches_.size()) {
                event.block.kind = BlockPollEvent::kTimeout;
                event.progress.resize(1);
                event.progress[0] = MakeFact(step_ + 1, false, true);
                event.progress[0].capture_time_ns = batch_times_.back();
            } else if (fixture_->endless) {
                std::unique_lock<std::mutex> lock(wait_mutex_);
                wait_cv_.wait_for(lock, std::chrono::milliseconds(100), [this] { return cancelled_.load(); });
                event.block.kind = cancelled_ ? BlockPollEvent::kCancelled : BlockPollEvent::kTimeout;
            } else if (step_ == batches_.size() + 1) {
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                event.block.kind = BlockPollEvent::kTimeout;
            } else {
                event.block.kind = BlockPollEvent::kEof;
            }
            ++step_;
            return event;
        }
        int ReadInputCounters(uint32_t, CaptureCounters* counters) const override {
            if (!counters) return EINVAL;
            *counters = {};
            counters->generation = generation_;
            return 0;
        }

     private:
        CaptureProgress MakeFact(uint64_t sequence, bool packet_seen, bool idle) const {
            CaptureProgress fact;
            fact.source_id = 7;
            fact.generation = generation_;
            fact.fact_sequence = sequence;
            fact.capture_time_ns = 1'000'000'000 + static_cast<int64_t>(sequence - 1);
            fact.packet_observed = packet_seen;
            fact.source_idle_confirmed = idle;
            fact.backlog = CaptureBacklog::kEmpty;
            return fact;
        }
        SchedulerCaptureFixture* fixture_;
        uint64_t generation_;
        std::shared_ptr<arrow::RecordBatch> batch_;
        int step_ = 0;
        bool released_ = false;
        std::atomic<bool> cancelled_{false};
        std::mutex wait_mutex_;
        std::condition_variable wait_cv_;
        std::vector<std::shared_ptr<arrow::RecordBatch>> batches_;
        std::vector<int64_t> batch_times_;
    };

    IBlockStreamChannel* Get(const char* category, const char* name) override {
        return category && name && std::string(category) == "capturetest" && name == std::string("live") ? &source_
                                                                                                         : nullptr;
    }
    void List(std::function<void(const char*, const char*, IBlockStreamChannel*)> callback) override {
        callback("capturetest", "live", &source_);
    }
    int CreateReader(const BlockStreamReaderConfig& config, IBlockStreamChannel** reader) override {
        if (!reader) return EINVAL;
        *reader = nullptr;
        if (!config.source_category || !config.source_name || std::string(config.source_category) != "capturetest" ||
            std::string(config.source_name) != "live")
            return ENOTSUP;
        *reader = new Reader(this, ++generation);
        ++create_calls;
        return 0;
    }
    void ReleaseReader(IBlockStreamChannel* reader) override {
        delete static_cast<Reader*>(reader);
        ++release_calls;
    }

    int create_calls = 0;
    int release_calls = 0;
    std::atomic<int> release_blocks{0};
    std::atomic<int> ready_readers{0};
    int poll_capture_calls = 0;
    uint64_t generation = 0;
    Mode mode = Mode::kNormal;
    std::vector<int64_t> timeline;
    size_t batch_size = 1;
    bool endless = false;
    bool control_tail = false;
    bool hold_last_release = false;

 private:
    Source source_;
};

static void AssertSchedulerE2eNpmBasicSchema(const std::shared_ptr<arrow::Schema>& schema) {
    struct ExpectedField {
        const char* name;
        arrow::Type::type type;
        bool nullable;
    };
    const std::vector<ExpectedField> expected = {
        {"session_id", arrow::Type::UINT64, false},
        {"observation_domain_id", arrow::Type::UINT64, false},
        {"revision", arrow::Type::UINT64, false},
        {"observed_at", arrow::Type::INT64, false},
        {"is_final", arrow::Type::BOOL, false},
        {"transport_protocol", arrow::Type::UINT8, false},
        {"a_ip", arrow::Type::UINT32, false},
        {"b_ip", arrow::Type::UINT32, false},
        {"a_port", arrow::Type::UINT16, false},
        {"b_port", arrow::Type::UINT16, false},
        {"first_ns", arrow::Type::INT64, false},
        {"last_ns", arrow::Type::INT64, false},
        {"packets_ab", arrow::Type::UINT64, false},
        {"packets_ba", arrow::Type::UINT64, false},
        {"wire_bytes_ab", arrow::Type::UINT64, false},
        {"wire_bytes_ba", arrow::Type::UINT64, false},
        {"primary_label_id", arrow::Type::UINT32, true},
        {"protocol_status", arrow::Type::STRING, false},
        {"protocol_id", arrow::Type::UINT16, true},
        {"protocol_sub_id", arrow::Type::UINT16, true},
        {"protocol", arrow::Type::STRING, true},
        {"end_reason", arrow::Type::STRING, true},
        {"wire_bytes_total", arrow::Type::UINT64, false},
        {"period_start_ns", arrow::Type::INT64, true},
        {"period_end_ns", arrow::Type::INT64, true},
        {"period_complete", arrow::Type::BOOL, true},
        {"interval_packets_ab", arrow::Type::UINT64, true},
        {"interval_packets_ba", arrow::Type::UINT64, true},
        {"interval_wire_bytes_ab", arrow::Type::UINT64, true},
        {"interval_wire_bytes_ba", arrow::Type::UINT64, true},
        {"interval_wire_bytes_total", arrow::Type::UINT64, true},
    };
    ASSERT_TRUE(schema != nullptr);
    ASSERT_EQ(schema->num_fields(), static_cast<int>(expected.size()));
    for (size_t index = 0; index < expected.size(); ++index) {
        const auto& actual = schema->field(static_cast<int>(index));
        ASSERT_EQ(actual->name(), expected[index].name);
        ASSERT_EQ(actual->type()->id(), expected[index].type);
        ASSERT_EQ(actual->nullable(), expected[index].nullable);
    }
    ASSERT_TRUE(schema->metadata() != nullptr);
    ASSERT_EQ(schema->metadata()->Get("flowsql.entity").ValueOrDie(), "basic_ipv4");
    ASSERT_EQ(schema->metadata()->Get("flowsql.schema_version").ValueOrDie(), "1");
    ASSERT_EQ(schema->metadata()->Get("flowsql.timestamp_unit").ValueOrDie(), "ns");
}

static void AssertSchedulerE2eNpmSessionSchema(const std::shared_ptr<arrow::Schema>& schema) {
    struct ExpectedField {
        const char* name;
        arrow::Type::type type;
        bool nullable;
    };
    const std::vector<ExpectedField> expected = {
        {"session_id", arrow::Type::UINT64, false},
        {"observation_domain_id", arrow::Type::UINT64, false},
        {"revision", arrow::Type::UINT64, false},
        {"observed_at", arrow::Type::INT64, false},
        {"is_final", arrow::Type::BOOL, false},
        {"transport_protocol", arrow::Type::UINT8, false},
        {"a_ip", arrow::Type::UINT32, false},
        {"b_ip", arrow::Type::UINT32, false},
        {"a_port", arrow::Type::UINT16, false},
        {"b_port", arrow::Type::UINT16, false},
        {"first_ns", arrow::Type::INT64, false},
        {"last_ns", arrow::Type::INT64, false},
        {"duration_ns", arrow::Type::INT64, false},
        {"primary_label_id", arrow::Type::UINT32, true},
        {"protocol_status", arrow::Type::STRING, false},
        {"protocol_id", arrow::Type::UINT16, true},
        {"protocol_sub_id", arrow::Type::UINT16, true},
        {"protocol", arrow::Type::STRING, true},
        {"end_reason", arrow::Type::STRING, true},
        {"packets_ab", arrow::Type::UINT64, false},
        {"packets_ba", arrow::Type::UINT64, false},
        {"wire_bytes_ab", arrow::Type::UINT64, false},
        {"wire_bytes_ba", arrow::Type::UINT64, false},
        {"payload_bytes_ab", arrow::Type::UINT64, false},
        {"payload_bytes_ba", arrow::Type::UINT64, false},
        {"rate_status", arrow::Type::STRING, false},
        {"wire_bps_ab", arrow::Type::DOUBLE, true},
        {"wire_bps_ba", arrow::Type::DOUBLE, true},
        {"payload_bps_ab", arrow::Type::DOUBLE, true},
        {"payload_bps_ba", arrow::Type::DOUBLE, true},
        {"tcp_unique_payload_bytes_ab", arrow::Type::UINT64, true},
        {"tcp_unique_payload_bytes_ba", arrow::Type::UINT64, true},
        {"tcp_unique_payload_bps_ab", arrow::Type::DOUBLE, true},
        {"tcp_unique_payload_bps_ba", arrow::Type::DOUBLE, true},
        {"tcp_handshake_status", arrow::Type::STRING, false},
        {"tcp_initiator", arrow::Type::STRING, true},
        {"tcp_handshake_duration_ns", arrow::Type::INT64, true},
        {"tcp_synack_rtt_ns", arrow::Type::INT64, true},
        {"tcp_rtt_status", arrow::Type::STRING, false},
        {"tcp_rtt_samples", arrow::Type::UINT64, true},
        {"tcp_rtt_min_ns", arrow::Type::INT64, true},
        {"tcp_rtt_mean_ns", arrow::Type::INT64, true},
        {"tcp_rtt_max_ns", arrow::Type::INT64, true},
        {"tcp_retransmission_status", arrow::Type::STRING, false},
        {"tcp_retrans_packets_ab", arrow::Type::UINT64, true},
        {"tcp_retrans_packets_ba", arrow::Type::UINT64, true},
        {"tcp_retrans_payload_bytes_ab", arrow::Type::UINT64, true},
        {"tcp_retrans_payload_bytes_ba", arrow::Type::UINT64, true},
        {"measurement_flags", arrow::Type::UINT32, false},
    };
    ASSERT_TRUE(schema != nullptr);
    ASSERT_EQ(schema->num_fields(), static_cast<int>(expected.size()));
    for (size_t index = 0; index < expected.size(); ++index) {
        const auto& actual = schema->field(static_cast<int>(index));
        ASSERT_EQ(actual->name(), expected[index].name);
        ASSERT_EQ(actual->type()->id(), expected[index].type);
        ASSERT_EQ(actual->nullable(), expected[index].nullable);
    }
    ASSERT_TRUE(schema->metadata() != nullptr);
    ASSERT_EQ(schema->metadata()->Get("flowsql.entity").ValueOrDie(), "session_ipv4");
    ASSERT_EQ(schema->metadata()->Get("flowsql.schema_version").ValueOrDie(), "1");
    ASSERT_EQ(schema->metadata()->Get("flowsql.timestamp_unit").ValueOrDie(), "ns");
    ASSERT_EQ(schema->metadata()->Get("flowsql.revision_semantics").ValueOrDie(), "cumulative");
    ASSERT_EQ(schema->metadata()->Get("flowsql.measurement_scope").ValueOrDie(), "single_capture_observed_packets");
}

static void WriteSchedulerE2eBinary(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good());
}

static std::string MakePcapSourceAddRequest(const std::string& name, const std::filesystem::path& path,
                                            const char* format = "pcap") {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("type");
    writer.String("pcapfile");
    writer.Key("name");
    writer.String(name.c_str());
    writer.Key("role");
    writer.String("source");
    writer.Key("options");
    writer.StartObject();
    writer.Key("path");
    writer.String(path.string().c_str());
    writer.Key("format");
    writer.String(format);
    writer.Key("batch_packets");
    writer.Uint(1);
    writer.EndObject();
    writer.EndObject();
    return buffer.GetString();
}

static std::string MakePcapSourceRemoveRequest(const std::string& name) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("type");
    writer.String("pcapfile");
    writer.Key("name");
    writer.String(name.c_str());
    writer.EndObject();
    return buffer.GetString();
}

struct CaptureFilterSnapshot {
    std::vector<int64_t> timestamps_ns;
    std::vector<uint64_t> sequences;
    std::vector<std::string> raw_packets;
};

static std::string MakeReq(const std::string& sql);

static CaptureFilterSnapshot ExecuteCaptureFilter(const fnRouterHandler& exec, IChannelRegistry* registry,
                                                  const std::string& channel_name, const std::string& dataframe_name,
                                                  const std::string& filter) {
    ASSERT_TRUE(exec != nullptr && registry != nullptr);
    std::string response;
    const std::string sql =
        "SELECT * FROM pcapfile." + channel_name + " WHERE " + filter + " INTO dataframe." + dataframe_name;
    ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(sql), response), error::OK);
    rapidjson::Document completed;
    completed.Parse(response.c_str());
    ASSERT_TRUE(!completed.HasParseError() && completed.IsObject());
    ASSERT_TRUE(completed.HasMember("status") && completed["status"].IsString());
    ASSERT_EQ(std::string(completed["status"].GetString()), "completed");

    auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(dataframe_name.c_str()));
    ASSERT_TRUE(output != nullptr);
    DataFrame frame;
    ASSERT_EQ(output->Read(&frame), 0);
    const auto batch = frame.ToArrow();
    ASSERT_TRUE(batch != nullptr && batch->schema()->Equals(packet::PacketSchema(), true));
    auto timestamp = std::dynamic_pointer_cast<arrow::Int64Array>(batch->GetColumnByName("timestamp_ns"));
    auto sequence = std::dynamic_pointer_cast<arrow::UInt64Array>(batch->GetColumnByName("sequence"));
    auto raw_data = std::dynamic_pointer_cast<arrow::BinaryArray>(batch->GetColumnByName("raw_data"));
    ASSERT_TRUE(timestamp && sequence && raw_data);

    CaptureFilterSnapshot snapshot;
    for (int64_t row = 0; row < batch->num_rows(); ++row) {
        snapshot.timestamps_ns.push_back(timestamp->Value(row));
        snapshot.sequences.push_back(sequence->Value(row));
        const auto bytes = raw_data->GetView(row);
        snapshot.raw_packets.emplace_back(bytes.data(), bytes.size());
    }
    ASSERT_EQ(registry->Unregister(dataframe_name.c_str()), 0);
    return snapshot;
}

static void AssertCaptureFilterSnapshotEqual(const CaptureFilterSnapshot& left, const CaptureFilterSnapshot& right) {
    ASSERT_EQ(left.timestamps_ns, right.timestamps_ns);
    ASSERT_EQ(left.sequences, right.sequences);
    ASSERT_EQ(left.raw_packets, right.raw_packets);
}

static std::shared_ptr<arrow::Buffer> SerializeBatch(const std::shared_ptr<arrow::RecordBatch>& batch) {
    auto sink = arrow::io::BufferOutputStream::Create().ValueOrDie();
    auto ipc_w = arrow::ipc::MakeStreamWriter(sink, batch->schema()).ValueOrDie();
    (void)ipc_w->WriteRecordBatch(*batch);
    (void)ipc_w->Close();
    return sink->Finish().ValueOrDie();
}

static int64_t CountRowsInIpc(const uint8_t* data, size_t len) {
    auto buf = std::make_shared<arrow::Buffer>(data, len);
    auto reader =
        arrow::ipc::RecordBatchStreamReader::Open(std::make_shared<arrow::io::BufferReader>(buf)).ValueOrDie();
    int64_t rows = 0;
    while (true) {
        auto batch = reader->Next().ValueOrDie();
        if (!batch) break;
        rows += batch->num_rows();
    }
    return rows;
}

static std::string MakeReq(const std::string& sql) {
    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("sql");
    w.String(sql.c_str());
    w.EndObject();
    return buf.GetString();
}

static std::string MakeStreamReq(const std::string& sql_text) {
    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("sql_text");
    w.String(sql_text.c_str());
    w.EndObject();
    return buf.GetString();
}

static std::string MakeTaskReq(const std::string& task_id) {
    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("task_id");
    w.String(task_id.c_str());
    w.EndObject();
    return buf.GetString();
}

static std::shared_ptr<arrow::RecordBatch> MakeStreamBatch(int64_t base, int64_t rows = 1) {
    auto schema = arrow::schema({arrow::field("v", arrow::int64())});
    arrow::Int64Builder b;
    for (int64_t i = 0; i < rows; ++i) {
        (void)b.Append(base + i);
    }
    auto arr = b.Finish().ValueOrDie();
    return arrow::RecordBatch::Make(schema, rows, {arr});
}

static std::string ParseStatus(const std::string& rsp) {
    rapidjson::Document d;
    d.Parse(rsp.c_str());
    if (d.HasParseError() || !d.IsObject() || !d.HasMember("status") || !d["status"].IsString()) {
        return "";
    }
    return d["status"].GetString();
}

static std::string ParseTaskId(const std::string& rsp) {
    rapidjson::Document d;
    d.Parse(rsp.c_str());
    if (d.HasParseError() || !d.IsObject() || !d.HasMember("runtime_task_id") || !d["runtime_task_id"].IsString()) {
        return "";
    }
    return d["runtime_task_id"].GetString();
}

static int ParseShardCount(const std::string& rsp) {
    rapidjson::Document d;
    d.Parse(rsp.c_str());
    if (d.HasParseError() || !d.IsObject() || !d.HasMember("shard_count") || !d["shard_count"].IsUint()) {
        return -1;
    }
    return static_cast<int>(d["shard_count"].GetUint());
}

static bool IsValidStreamChannelList(const std::string& rsp) {
    rapidjson::Document d;
    d.Parse(rsp.c_str());
    if (d.HasParseError() || !d.IsObject() || !d.HasMember("channels") || !d["channels"].IsArray()) {
        return false;
    }
    const auto& arr = d["channels"].GetArray();
    for (auto it = arr.Begin(); it != arr.End(); ++it) {
        if (!it->IsObject()) return false;
        if (!it->HasMember("type") || !(*it)["type"].IsString()) return false;
        if (!it->HasMember("name") || !(*it)["name"].IsString()) return false;
        if (!it->HasMember("status") || !(*it)["status"].IsString()) return false;
    }
    return true;
}

class ParallelPassthroughStreamOperator final : public IOperator, public IStreamOperator {
 public:
    std::string Category() override { return "builtin"; }
    std::string Name() override { return "passthrough_stream"; }
    std::string Description() override { return "test parallel passthrough stream op"; }
    OperatorPosition Position() override { return OperatorPosition::DATA; }

    int Work(IChannel*, IChannel*) override { return -1; }
    int Configure(const char*, const char*) override { return 0; }

    int Init(const char*, const StreamSinkContext& sink_ctx) override {
        last_error_.clear();
        output_.reset();
        if (!sink_ctx.sink_channel) {
            last_error_ = "sink channel is null";
            return -1;
        }
        if (sink_ctx.sink_type == ChannelType::kStream) {
            auto* out = dynamic_cast<IStreamChannel*>(sink_ctx.sink_channel);
            if (!out) {
                last_error_ = "stream sink cast failed";
                return -1;
            }
            output_ = std::shared_ptr<IStreamChannel>(out, [](IStreamChannel*) {});
            return 0;
        }
        if (sink_ctx.sink_type == ChannelType::kDataFrame) {
            auto* appendable = dynamic_cast<IAppendableDataFrameChannel*>(sink_ctx.sink_channel);
            if (!appendable) {
                last_error_ = "dataframe sink must be appendable";
                return -1;
            }
            output_ = StreamChannelAdapter::MakeDataFrameAppend(
                "stream_adapter", sink_ctx.into_raw,
                std::shared_ptr<IAppendableDataFrameChannel>(appendable, [](IAppendableDataFrameChannel*) {}));
            return output_ ? 0 : -1;
        }
        if (sink_ctx.sink_type == ChannelType::kDatabase) {
            auto* db = dynamic_cast<IDatabaseChannel*>(sink_ctx.sink_channel);
            if (!db) {
                last_error_ = "database sink cast failed";
                return -1;
            }
            if (sink_ctx.table_name.empty()) {
                last_error_ = "builtin stream operator requires explicit table, use INTO <db_type>.<db_name>.<table>";
                return -1;
            }
            output_ = StreamChannelAdapter::MakeDatabaseWriter(
                "stream_adapter", sink_ctx.into_raw, std::shared_ptr<IDatabaseChannel>(db, [](IDatabaseChannel*) {}),
                sink_ctx.table_name);
            return output_ ? 0 : -1;
        }
        last_error_ = "unsupported sink type";
        return -1;
    }

    int OnSchemaReady(std::shared_ptr<arrow::Schema>) override { return 0; }

    int Process(const arrow::RecordBatch& batch, int64_t ts_ms) override {
        if (!output_) return -1;
        return output_->Put(batch.Slice(0, batch.num_rows()), ts_ms);
    }

    int Tick(int64_t) override { return 0; }
    int Flush() override { return 0; }
    std::string GetStats() override { return "{}"; }
    std::string LastError() override { return last_error_; }

    ParallelStrategy GetParallelStrategy() const override { return ParallelStrategy::STATELESS; }
    int GetParallelism() const override { return 4; }

 private:
    std::shared_ptr<IStreamChannel> output_;
    std::string last_error_;
};

struct ParameterCaptureStreamState {
    void Record(const char* with_params_json) {
        std::unique_lock<std::mutex> guard(mutex);
        with_params.emplace_back(with_params_json ? with_params_json : "");
        if (block_init) {
            init_entered = true;
            cv.notify_all();
            ASSERT_TRUE(cv.wait_for(guard, std::chrono::seconds(5), [&] { return !block_init; }));
        }
    }

    std::vector<std::string> Snapshot() const {
        std::lock_guard<std::mutex> guard(mutex);
        return with_params;
    }

    void Clear() {
        std::lock_guard<std::mutex> guard(mutex);
        with_params.clear();
    }

    mutable std::mutex mutex;
    std::condition_variable cv;
    bool block_init = false;
    bool init_entered = false;
    std::vector<std::string> with_params;
};

class ParameterCaptureStreamOperator final : public IOperator, public IStreamOperator {
 public:
    explicit ParameterCaptureStreamOperator(std::shared_ptr<ParameterCaptureStreamState> state)
        : state_(std::move(state)) {}

    std::string Category() override { return "custom"; }
    std::string Name() override { return "parameter_capture_stream"; }
    std::string Description() override { return "captures Scheduler WITH parameter JSON"; }
    OperatorPosition Position() override { return OperatorPosition::DATA; }

    int Work(IChannel*, IChannel*) override { return -1; }
    int Configure(const char*, const char*) override { return 0; }

    int Init(const char* with_params_json, const StreamSinkContext& sink_ctx) override {
        if (!state_ || sink_ctx.sink_type != ChannelType::kStream) return -1;
        auto* output = dynamic_cast<IStreamChannel*>(sink_ctx.sink_channel);
        if (!output) return -1;
        output_ = std::shared_ptr<IStreamChannel>(output, [](IStreamChannel*) {});
        state_->Record(with_params_json);
        return 0;
    }

    int OnSchemaReady(std::shared_ptr<arrow::Schema>) override { return 0; }

    int Process(const arrow::RecordBatch& batch, int64_t ts_ms) override {
        return output_ ? output_->Put(batch.Slice(0, batch.num_rows()), ts_ms) : -1;
    }

    int Tick(int64_t) override { return 0; }
    int Flush() override { return 0; }
    std::string GetStats() override { return "{}"; }

 private:
    std::shared_ptr<ParameterCaptureStreamState> state_;
    std::shared_ptr<IStreamChannel> output_;
};

class DbDirectWriterStreamOperator final : public IOperator, public IStreamOperator {
 public:
    std::string Category() override { return "custom"; }
    std::string Name() override { return "db_direct_writer_stream"; }
    std::string Description() override { return "test stream op writes to database channel directly"; }
    OperatorPosition Position() override { return OperatorPosition::DATA; }

    int Work(IChannel*, IChannel*) override { return -1; }
    int Configure(const char*, const char*) override { return 0; }

    int Init(const char*, const StreamSinkContext& sink_ctx) override {
        last_error_.clear();
        auto* db = dynamic_cast<IDatabaseChannel*>(sink_ctx.sink_channel);
        if (!db) {
            last_error_ = "output must be IDatabaseChannel";
            return -1;
        }
        db_ = std::shared_ptr<IDatabaseChannel>(db, [](IDatabaseChannel*) {});
        total_rows_ = 0;
        return 0;
    }

    int OnSchemaReady(std::shared_ptr<arrow::Schema>) override {
        if (!db_) return -1;
        if (db_->ExecuteSql("CREATE TABLE IF NOT EXISTS t44_two_segment_custom(total_rows INTEGER)") != 0) {
            last_error_ = "create table failed";
            return -1;
        }
        return 0;
    }

    int Process(const arrow::RecordBatch& batch, int64_t) override {
        total_rows_ += batch.num_rows();
        return 0;
    }

    int Tick(int64_t) override { return 0; }

    int Flush() override {
        if (!db_) return 0;
        if (total_rows_ <= 0) return 0;
        const std::string sql =
            "INSERT INTO t44_two_segment_custom(total_rows) VALUES (" + std::to_string(total_rows_) + ")";
        if (db_->ExecuteSql(sql.c_str()) != 0) {
            last_error_ = "insert failed";
            return -1;
        }
        return 0;
    }

    std::string GetStats() override { return "{}"; }
    std::string LastError() override { return last_error_; }

 private:
    std::shared_ptr<IDatabaseChannel> db_;
    int64_t total_rows_ = 0;
    std::string last_error_;
};

class SlowPassthroughStreamOperator final : public IOperator, public IStreamOperator {
 public:
    std::string Category() override { return "custom"; }
    std::string Name() override { return "slow_passthrough_stream"; }
    std::string Description() override { return "slow stream passthrough for coordinated-drop e2e"; }
    OperatorPosition Position() override { return OperatorPosition::DATA; }

    int Work(IChannel*, IChannel*) override { return -1; }
    int Configure(const char*, const char*) override { return 0; }

    int Init(const char*, const StreamSinkContext& sink_ctx) override {
        last_error_.clear();
        output_.reset();
        if (sink_ctx.sink_type != ChannelType::kStream) {
            last_error_ = "slow passthrough requires stream sink";
            return -1;
        }
        auto* out = dynamic_cast<IStreamChannel*>(sink_ctx.sink_channel);
        if (!out) {
            last_error_ = "stream sink cast failed";
            return -1;
        }
        output_ = std::shared_ptr<IStreamChannel>(out, [](IStreamChannel*) {});
        return 0;
    }

    int OnSchemaReady(std::shared_ptr<arrow::Schema>) override { return 0; }

    int Process(const arrow::RecordBatch& batch, int64_t ts_ms) override {
        if (!output_) return -1;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return output_->Put(batch.Slice(0, batch.num_rows()), ts_ms);
    }

    int Tick(int64_t) override { return 0; }
    int Flush() override { return 0; }
    std::string GetStats() override { return "{}"; }
    std::string LastError() override { return last_error_; }

 private:
    std::shared_ptr<IStreamChannel> output_;
    std::string last_error_;
};

static bool ListContainsTaskId(const std::string& rsp, const std::string& task_id) {
    rapidjson::Document d;
    d.Parse(rsp.c_str());
    if (d.HasParseError() || !d.IsObject() || !d.HasMember("tasks") || !d["tasks"].IsArray()) {
        return false;
    }
    const auto& arr = d["tasks"];
    for (rapidjson::SizeType i = 0; i < arr.Size(); ++i) {
        const auto& item = arr[i];
        if (!item.IsObject()) continue;
        if (!item.HasMember("task_id") || !item["task_id"].IsString()) continue;
        if (task_id == item["task_id"].GetString()) return true;
    }
    return false;
}

static fnRouterHandler FindRouteHandler(PluginLoader* loader, const char* method, const char* uri) {
    fnRouterHandler h;
    loader->Traverse(IID_ROUTER_HANDLE, [&](void* p) -> int {
        auto* rh = static_cast<IRouterHandle*>(p);
        rh->EnumRoutes([&](const RouteItem& item) {
            if (item.method == method && item.uri == uri) {
                h = item.handler;
            }
        });
        return h ? -1 : 0;
    });
    return h;
}

static fnRouterHandler FindExecuteHandler(PluginLoader* loader) {
    return FindRouteHandler(loader, "POST", "/scheduler/batch/execute");
}

static void SeedSourceTable(IDatabaseChannel* db, const char* table) {
    auto schema = arrow::schema({
        arrow::field("id", arrow::int64()),
        arrow::field("name", arrow::utf8()),
        arrow::field("score", arrow::float64()),
    });
    arrow::Int64Builder id_b;
    arrow::StringBuilder name_b;
    arrow::DoubleBuilder score_b;
    (void)id_b.Append(1);
    (void)id_b.Append(2);
    (void)id_b.Append(3);
    (void)name_b.Append("a");
    (void)name_b.Append("b");
    (void)name_b.Append("c");
    (void)score_b.Append(10.0);
    (void)score_b.Append(20.0);
    (void)score_b.Append(30.0);
    auto batch = arrow::RecordBatch::Make(schema, 3,
                                          {
                                              id_b.Finish().ValueOrDie(),
                                              name_b.Finish().ValueOrDie(),
                                              score_b.Finish().ValueOrDie(),
                                          });

    IBatchWriter* writer = nullptr;
    ASSERT_EQ(db->CreateWriter(table, &writer), 0);
    ASSERT_TRUE(writer != nullptr);
    auto buf = SerializeBatch(batch);
    ASSERT_EQ(writer->Write(buf->data(), static_cast<size_t>(buf->size())), 0);
    BatchWriteStats stats;
    writer->Close(&stats);
    writer->Release();
    ASSERT_EQ(stats.rows_written, 3);
}

static bool DrainStreamInt64Columns(IStreamChannel* ch, std::vector<int64_t>* col0,
                                    std::vector<int64_t>* col1 = nullptr) {
    if (!ch || !col0) return false;
    col0->clear();
    if (col1) col1->clear();
    bool saw_eof = false;
    for (int i = 0; i < 400; ++i) {
        PollEvent ev = ch->PollNext(10);
        if (ev.kind == PollEventKind::kData && ev.batch.data) {
            auto c0 = std::dynamic_pointer_cast<arrow::Int64Array>(ev.batch.data->column(0));
            if (!c0) continue;
            std::shared_ptr<arrow::Int64Array> c1;
            if (col1) c1 = std::dynamic_pointer_cast<arrow::Int64Array>(ev.batch.data->column(1));
            for (int64_t r = 0; r < ev.batch.data->num_rows(); ++r) {
                col0->push_back(c0->Value(r));
                if (col1 && c1) col1->push_back(c1->Value(r));
            }
            continue;
        }
        if (ev.kind == PollEventKind::kEof) {
            saw_eof = true;
            break;
        }
    }
    return saw_eof;
}

static int64_t QueryCount(IDatabaseChannel* db, const std::string& query) {
    IBatchReader* reader = nullptr;
    if (db->CreateReader(query.c_str(), &reader) != 0 || !reader) return -1;
    int64_t rows = 0;
    while (true) {
        const uint8_t* data = nullptr;
        size_t len = 0;
        int rc = reader->Next(&data, &len);
        if (rc == 1) break;
        if (rc != 0) {
            rows = -1;
            break;
        }
        rows += CountRowsInIpc(data, len);
    }
    reader->Close();
    reader->Release();
    return rows;
}

class SchedulerDnsBudget final : public npm::INpmTaskBudget {
 public:
    npm::NpmBudgetError Reserve(npm::NpmBudgetCategory, uint64_t bytes) override {
        usage_.pending_output_bytes += bytes;
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetError Release(npm::NpmBudgetCategory, uint64_t bytes) override {
        ASSERT_TRUE(usage_.pending_output_bytes >= bytes);
        usage_.pending_output_bytes -= bytes;
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetUsage Usage() const override { return usage_; }

 private:
    npm::NpmBudgetUsage usage_;
};

static std::shared_ptr<arrow::RecordBatch> MakeSchedulerDnsRows(const npm::NpmEntityDescriptor& entity) {
    std::vector<std::shared_ptr<arrow::Array>> columns;
    for (const auto& field : entity.schema->fields()) {
        std::unique_ptr<arrow::ArrayBuilder> builder;
        ASSERT_TRUE(arrow::MakeBuilder(arrow::default_memory_pool(), field->type(), &builder).ok());
        if (field->nullable()) {
            ASSERT_TRUE(builder->AppendNull().ok());
        } else {
            switch (field->type()->id()) {
                case arrow::Type::UINT64:
                    ASSERT_TRUE(static_cast<arrow::UInt64Builder*>(builder.get())->Append(1).ok());
                    break;
                case arrow::Type::UINT32:
                    ASSERT_TRUE(static_cast<arrow::UInt32Builder*>(builder.get())->Append(0).ok());
                    break;
                case arrow::Type::UINT16:
                    ASSERT_TRUE(static_cast<arrow::UInt16Builder*>(builder.get())->Append(9).ok());
                    break;
                case arrow::Type::UINT8:
                    ASSERT_TRUE(static_cast<arrow::UInt8Builder*>(builder.get())->Append(17).ok());
                    break;
                case arrow::Type::INT64:
                    ASSERT_TRUE(static_cast<arrow::Int64Builder*>(builder.get())->Append(100).ok());
                    break;
                case arrow::Type::BOOL:
                    ASSERT_TRUE(static_cast<arrow::BooleanBuilder*>(builder.get())->Append(true).ok());
                    break;
                case arrow::Type::STRING:
                    ASSERT_TRUE(static_cast<arrow::StringBuilder*>(builder.get())
                                    ->Append(field->name() == "outcome" ? "response_only" : "endpoint")
                                    .ok());
                    break;
                default:
                    ASSERT_TRUE(false);
            }
        }
        std::shared_ptr<arrow::Array> array;
        ASSERT_TRUE(builder->Finish(&array).ok());
        columns.push_back(std::move(array));
    }
    auto rows = arrow::RecordBatch::Make(entity.schema, 1, std::move(columns));
    ASSERT_TRUE(rows->ValidateFull().ok());
    return rows;
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::puts("=== Scheduler E2E Tests (Story 9.3) ===");

    const std::string suffix = std::to_string(::getpid());
    const std::filesystem::path db_path = std::filesystem::temp_directory_path() / ("flowsql_s9_3_" + suffix + ".db");
    const std::filesystem::path data_dir = std::filesystem::temp_directory_path() / ("flowsql_s9_3_df_" + suffix);
    const std::filesystem::path operator_db_dir =
        std::filesystem::temp_directory_path() / ("flowsql_s9_3_catalog_" + suffix);
    const std::filesystem::path operator_db_path = operator_db_dir / "operator_catalog.db";
    const std::filesystem::path binaddon_upload_dir =
        std::filesystem::temp_directory_path() / ("flowsql_s9_3_binaddon_" + suffix);
    const std::filesystem::path stream_cfg =
        std::filesystem::temp_directory_path() / ("flowsql_s9_3_stream_" + suffix + ".yml");
    const std::filesystem::path stream_meta_db =
        std::filesystem::temp_directory_path() / ("flowsql_s9_3_stream_meta_" + suffix + ".db");
    const std::filesystem::path pcap_ok =
        std::filesystem::temp_directory_path() / ("flowsql_scheduler_pcap_ok_" + suffix + ".pcap");
    const std::filesystem::path pcap_error =
        std::filesystem::temp_directory_path() / ("flowsql_scheduler_pcap_error_" + suffix + ".pcap");
    const std::filesystem::path pcap_micro =
        std::filesystem::temp_directory_path() / ("flowsql_scheduler_pcap_micro_" + suffix + ".pcap");
    const std::filesystem::path pcap_nano =
        std::filesystem::temp_directory_path() / ("flowsql_scheduler_pcap_nano_" + suffix + ".pcap");
    const std::filesystem::path pcapng_offset =
        std::filesystem::temp_directory_path() / ("flowsql_scheduler_pcapng_offset_" + suffix + ".pcapng");
    const std::filesystem::path pcap_npm_basic =
        std::filesystem::temp_directory_path() / ("flowsql_scheduler_npm_basic_ipv4_" + suffix + ".pcap");
    const std::filesystem::path pcap_npm_http1 =
        std::filesystem::temp_directory_path() / ("flowsql_scheduler_npm_http1_" + suffix + ".pcap");
    const std::filesystem::path pcap_npm_tls =
        std::filesystem::temp_directory_path() / ("flowsql_scheduler_npm_tls_" + suffix + ".pcap");
    const std::filesystem::path pcap_npm_icmp =
        std::filesystem::temp_directory_path() / ("flowsql_scheduler_npm_icmp_" + suffix + ".pcap");
    std::filesystem::remove(db_path);
    std::filesystem::remove(stream_cfg);
    std::filesystem::remove(stream_meta_db);
    std::filesystem::remove(pcap_ok);
    std::filesystem::remove(pcap_error);
    std::filesystem::remove(pcap_micro);
    std::filesystem::remove(pcap_nano);
    std::filesystem::remove(pcapng_offset);
    std::filesystem::remove(pcap_npm_basic);
    std::filesystem::remove(pcap_npm_http1);
    std::filesystem::remove(pcap_npm_tls);
    std::filesystem::remove(pcap_npm_icmp);
    std::filesystem::remove_all(operator_db_dir);
    std::filesystem::remove_all(binaddon_upload_dir);
    std::filesystem::create_directories(data_dir);
    std::filesystem::create_directories(operator_db_dir);
    WriteSchedulerE2eBinary(pcap_ok, MakeSchedulerE2ePcap(false));
    WriteSchedulerE2eBinary(pcap_error, MakeSchedulerE2ePcap(true));
    WriteSchedulerE2eBinary(pcap_micro, MakeSchedulerE2eClassicCapture(false, {{3, 750000, {0x31, 0x31, 0x31, 0x31}},
                                                                               {1, 250000, {0x32, 0x32, 0x32, 0x32}},
                                                                               {2, 500000, {0x33, 0x33, 0x33, 0x33}}}));
    WriteSchedulerE2eBinary(pcap_nano,
                            MakeSchedulerE2eClassicCapture(true, {{1, 100, {0x41, 0x41, 0x41, 0x41}},
                                                                  {1, 123456789, {0x42, 0x42, 0x42, 0x42}},
                                                                  {1, 200000000, {0x43, 0x43, 0x43, 0x43}}}));
    WriteSchedulerE2eBinary(pcapng_offset, MakeSchedulerE2ePcapngCapture(9, -2,
                                                                         {{3500000000ULL, {0x51, 0x51, 0x51, 0x51}},
                                                                          {3123456789ULL, {0x52, 0x52, 0x52, 0x52}},
                                                                          {4500000000ULL, {0x53, 0x53, 0x53, 0x53}}}));
    WriteSchedulerE2eBinary(pcap_npm_basic,
                            MakeSchedulerE2eClassicCapture(false, {{1, 0, MakeSchedulerE2eTcpRstPacket()}}));
    WriteSchedulerE2eBinary(pcap_npm_http1, MakeSchedulerE2eHttp1Capture());
    WriteSchedulerE2eBinary(pcap_npm_tls, MakeSchedulerE2eTlsCapture());
    WriteSchedulerE2eBinary(pcap_npm_icmp, MakeSchedulerE2eIcmpCapture());

    {
        std::ofstream out(stream_cfg);
        ASSERT_TRUE(out.is_open());
        out << "channels:\n";
        out << "  stream_channels:\n";
        out << "    - type: ring\n";
        out << "      name: in\n";
        out << "      role: both\n      options: "
               "{\"ring_size\":256,\"batch_rows\":128,\"overflow\":\"drop\",\"ring_mode\":\"spsc\",\"finite\":false}\n";
        out << "    - type: ring\n";
        out << "      name: out\n";
        out << "      role: both\n      options: "
               "{\"ring_size\":256,\"batch_rows\":128,\"overflow\":\"drop\",\"ring_mode\":\"spsc\",\"finite\":false}\n";
        out << "    - type: ring\n";
        out << "      name: stop_in\n";
        out << "      role: both\n      options: "
               "{\"ring_size\":256,\"batch_rows\":128,\"overflow\":\"drop\",\"ring_mode\":\"spsc\",\"finite\":false}\n";
        out << "    - type: ring\n";
        out << "      name: stop_out\n";
        out << "      role: both\n      options: "
               "{\"ring_size\":256,\"batch_rows\":128,\"overflow\":\"drop\",\"ring_mode\":\"spsc\",\"finite\":false}\n";
        out << "    - type: ring\n";
        out << "      name: svc_out\n";
        out << "      role: both\n      options: "
               "{\"ring_size\":256,\"batch_rows\":128,\"overflow\":\"drop\",\"ring_mode\":\"spsc\",\"finite\":false}\n";
        out << "    - type: ring\n";
        out << "      name: df_out\n";
        out << "      role: both\n      options: "
               "{\"ring_size\":256,\"batch_rows\":128,\"overflow\":\"drop\",\"ring_mode\":\"spsc\",\"finite\":false}\n";
        out << "    - type: tcp_session_mock\n";
        out << "      name: tcp_src\n";
        out << "      role: both\n      options: "
               "{\"mode\":\"keyed\",\"total_records\":64,\"batch_rows\":8,\"partition_count\":4,\"emit_interval_ms\":0,"
               "\"ring_size\":256,\"overflow\":\"drop\"}\n";
        out << "    - type: tcp_session_mock\n";
        out << "      name: tcp_src_stateless\n";
        out << "      role: both\n      options: "
               "{\"mode\":\"stateless\",\"total_records\":64,\"batch_rows\":8,\"emit_interval_ms\":0,\"ring_size\":256,"
               "\"overflow\":\"drop\"}\n";
        out.flush();
    }

    PluginLoader* loader = PluginLoader::Single();
    SchedulerE2eProtocol pcap_protocol;
    SchedulerE2eBlockOperator block_operator;
    SchedulerE2eTransformProvider packet_transform("packet_to_protocol", SchedulerE2eTransformKind::kPacketToProtocol);
    SchedulerE2eTransformProvider passthrough_transform("protocol_passthrough",
                                                        SchedulerE2eTransformKind::kPassthrough);
    SchedulerE2eTransformProvider parameter_capture_transform("parameter_capture",
                                                              SchedulerE2eTransformKind::kAnyPassthrough);
    SchedulerE2eTransformProvider stop_capture_transform("stop_capture", SchedulerE2eTransformKind::kStopOnFirst);
    DatabaseInputProvider database_input_provider;
    SchedulerE2eManagedTrace managed_trace;
    SchedulerE2eManagedProvider managed_transform(&managed_trace);
    SchedulerCaptureFixture capture_fixture;
    SchedulerHttp1Labeling http1_labeling;
    loader->Regist(IID_BLOCK_TRANSFORM_OPERATOR, &database_input_provider);
    loader->Regist(IID_PROTOCOL, &pcap_protocol);
    loader->Regist(IID_BLOCK_STREAM_OPERATOR, &block_operator);
    loader->Regist(IID_BLOCK_TRANSFORM_OPERATOR, &packet_transform);
    loader->Regist(IID_BLOCK_TRANSFORM_OPERATOR, &passthrough_transform);
    loader->Regist(IID_BLOCK_TRANSFORM_OPERATOR, &parameter_capture_transform);
    loader->Regist(IID_BLOCK_TRANSFORM_OPERATOR, &stop_capture_transform);
    loader->Regist(IID_BLOCK_TRANSFORM_OPERATOR, &managed_transform);
    loader->Regist(IID_BLOCK_STREAM_FACTORY, static_cast<IBlockStreamFactory*>(&capture_fixture));
    loader->Regist(IID_BLOCK_STREAM_READER_FACTORY, static_cast<IBlockStreamReaderFactory*>(&capture_fixture));
    loader->Regist(IID_BLOCK_STREAM_CHANNEL_DESCRIPTOR, static_cast<IBlockStreamChannelDescriptor*>(&capture_fixture));
    loader->Regist(IID_FLOW_LABELING_PROVIDER, static_cast<IFlowLabelingProvider*>(&http1_labeling));
    const char* libs[] = {
        "libflowsql_config_channel.so", "libflowsql_database.so",     "libflowsql_builtin.so",
        "libflowsql_catalog.so",        "libflowsql_npi.so",          "libflowsql_pcapfile.so",
        "libflowsql_scheduler.so",      "libflowsql_binaddon.so",     "libflowsql_stream.so",
        "libflowsql_task.so",           "libflowsql_npm_metadata.so",
    };
    std::string db_opt = "type=sqlite;name=local;path=" + db_path.string();
    std::string catalog_opt = "data_dir=" + data_dir.string() + ";operator_db_path=" + operator_db_path.string();
    std::string npi_opt = std::string("{\"ldfile\":\"") + FLOWSQL_NPI_PROTOCOLS_PATH + "\",\"concurrency\":2}";
    std::string binaddon_opt =
        "operator_db_path=" + operator_db_path.string() + ";upload_dir=" + binaddon_upload_dir.string();
    std::string stream_opt = "config_file=" + stream_cfg.string() + ";db_path=" + stream_meta_db.string();
    std::string config_opt = "db_path=" + (data_dir / "contract_config.db").string();
    std::string scheduler_opt = "result_dir=" + (data_dir / "results").string();
    std::string task_opt = "db_path=" + (data_dir / "tasks.db").string();
    const char* opts[] = {config_opt.c_str(),
                          db_opt.c_str(),
                          nullptr,
                          catalog_opt.c_str(),
                          npi_opt.c_str(),
                          nullptr,
                          scheduler_opt.c_str(),
                          binaddon_opt.c_str(),
                          stream_opt.c_str(),
                          task_opt.c_str(),
                          nullptr};
    ASSERT_EQ(loader->Load(get_absolute_process_path(), libs, opts, std::size(libs)), 0);
    std::puts("[INFO] plugins loaded");

    IProtocol* npi_protocol = nullptr;
    loader->Traverse(IID_PROTOCOL, [&](void* value) {
        auto* candidate = static_cast<IProtocol*>(value);
        if (candidate != &pcap_protocol) {
            npi_protocol = candidate;
            return -1;
        }
        return 0;
    });
    ASSERT_TRUE(npi_protocol != nullptr);
    pcap_protocol.SetDelegate(npi_protocol);
    ASSERT_EQ(loader->StartAll(), 0);
    auto* operator_catalog = static_cast<IOperatorCatalog*>(loader->First(IID_OPERATOR_CATALOG));
    ASSERT_TRUE(operator_catalog != nullptr);
    for (const char* name : {"passthrough", "concat", "hstack", "passthrough_stream", "count_window_stream",
                             "dataframe_dispatch_stream", "tcp_service_merge_stream"}) {
        ASSERT_TRUE(operator_catalog->QueryStatus("builtin", name) != OperatorStatus::kNotFound);
    }

    std::puts("[INFO] plugins started");
    auto publish_labels = FindRouteHandler(loader, "POST", "/channels/config/publish");
    ASSERT_TRUE(publish_labels != nullptr);
    std::string labeling_response;
    // The synthetic matcher is local; its exact configuration must also exist in the real contract registry.
    ASSERT_EQ(publish_labels("/channels/config/publish",
                             R"({"name":"http1-e2e","expected_current_revision":0,"format":"yaml",)"
                             R"("schema_id":"flowsql.io/flow-labeling","content_base64":"bGFiZWxzOiBbXQ=="})",
                             labeling_response),
              error::OK);
    rapidjson::Document labeling_revision;
    labeling_revision.Parse(labeling_response.c_str());
    ASSERT_TRUE(!labeling_revision.HasParseError() && labeling_revision["revision"].GetUint64() == 1);

    auto* factory = static_cast<IDatabaseFactory*>(loader->First(IID_DATABASE_FACTORY));
    auto* registry = static_cast<IChannelRegistry*>(loader->First(IID_CHANNEL_REGISTRY));
    auto* stream_factory = static_cast<IStreamFactory*>(loader->First(IID_STREAM_FACTORY));
    auto* op_registry = static_cast<IOperatorRegistry*>(loader->First(IID_OPERATOR_REGISTRY));
    auto* capability_registry =
        static_cast<ICppOperatorPluginRegistry*>(loader->First(IID_CPP_OPERATOR_PLUGIN_REGISTRY));
    auto* binaddon_host = static_cast<IBinAddonHost*>(loader->First(IID_BINADDON_HOST));
    auto* binaddon_plugin = dynamic_cast<IPlugin*>(binaddon_host);
    auto* filter_domain_resolver = static_cast<IFilterDomainResolver*>(loader->First(IID_FILTER_DOMAIN_RESOLVER));
    ASSERT_TRUE(factory != nullptr);
    ASSERT_TRUE(registry != nullptr);
    ASSERT_TRUE(stream_factory != nullptr);
    ASSERT_TRUE(op_registry != nullptr);
    ASSERT_TRUE(capability_registry != nullptr);
    ASSERT_TRUE(binaddon_host != nullptr);
    ASSERT_TRUE(binaddon_plugin != nullptr);
    ASSERT_TRUE(filter_domain_resolver != nullptr);
    managed_transform.SetDatabaseFactory(factory);
    auto* db = dynamic_cast<IDatabaseChannel*>(factory->Get("sqlite", "local"));
    ASSERT_TRUE(db != nullptr);

    SeedSourceTable(db, "src");
    std::puts("[INFO] source table seeded");
    auto exec = FindExecuteHandler(loader);
    auto stream_exec = FindRouteHandler(loader, "POST", "/scheduler/stream/execute");
    auto stream_stop = FindRouteHandler(loader, "POST", "/scheduler/stream/stop");
    auto stream_status = FindRouteHandler(loader, "POST", "/scheduler/stream/status");
    auto stream_list = FindRouteHandler(loader, "POST", "/scheduler/stream/list");
    auto stream_add = FindRouteHandler(loader, "POST", "/channels/stream/add");
    auto stream_remove = FindRouteHandler(loader, "POST", "/channels/stream/remove");
    auto stream_reset = FindRouteHandler(loader, "POST", "/channels/stream/reset");
    auto stream_definitions_query = FindRouteHandler(loader, "POST", "/channels/stream/definitions/query");
    auto sql_classify = FindRouteHandler(loader, "POST", "/scheduler/sql/classify");
    auto upload = FindRouteHandler(loader, "POST", "/operators/upload");
    auto detail = FindRouteHandler(loader, "POST", "/operators/detail");
    auto activate = FindRouteHandler(loader, "POST", "/operators/activate");
    auto deactivate = FindRouteHandler(loader, "POST", "/operators/deactivate");
    auto delete_operator = FindRouteHandler(loader, "POST", "/operators/delete");
    auto upsert_batch = FindRouteHandler(loader, "POST", "/operators/upsert_batch");
    ASSERT_TRUE(exec != nullptr);
    ASSERT_TRUE(stream_exec != nullptr);
    ASSERT_TRUE(stream_stop != nullptr);
    ASSERT_TRUE(stream_status != nullptr);
    ASSERT_TRUE(stream_list != nullptr);
    ASSERT_TRUE(stream_add != nullptr);
    ASSERT_TRUE(stream_remove != nullptr);

    {
        const auto modify = FindRouteHandler(loader, "POST", "/channels/stream/modify");
        ASSERT_TRUE(modify != nullptr);
        for (const char* invalid :
             {R"({"type":"ring","name":"in","option":"ring_size=256"})",
              R"({"config":{"type":"ring","name":"in","options":{}}})", R"({"type":"ring","name":"in","options":"{}"})",
              R"({"type":"ring","name":"in","role":42,"options":{}})"}) {
            std::string response;
            ASSERT_EQ(stream_add("/channels/stream/add", invalid, response), error::BAD_REQUEST);
            ASSERT_EQ(modify("/channels/stream/modify", invalid, response), error::BAD_REQUEST);
        }
        const auto manager = static_cast<IStreamManager*>(loader->First(IID_STREAM_MANAGER));
        ASSERT_TRUE(manager != nullptr);
        ASSERT_TRUE(manager->AddChannel("ring", "invalid_old_option", "ring_size=256") != 0);
        ASSERT_TRUE(manager->ModifyChannel("ring", "in", "ring_size=256") != 0);
    }

    {
        for (int failure = 0; failure <= 12; ++failure) {
            database_input_provider.trace = {};
            database_input_provider.trace.failure = failure;
            std::string response;
            const auto rc =
                exec("/scheduler/batch/execute",
                     MakeReq("SELECT * FROM sqlite.local USING test.database_input INTO dataframe.database_input"),
                     response);
            if (failure == 0 || failure == 5 || failure == 9 || failure == 10)
                ASSERT_EQ(rc, error::OK);
            else
                ASSERT_TRUE(rc != error::OK);
            ASSERT_EQ(database_input_provider.trace.progress_accepted,
                      (failure == 0 || failure == 4 || failure == 5 || failure == 7 || failure == 9 || failure == 10 ||
                       failure == 12)
                          ? 1
                          : 0);
            if (failure == 6 || failure == 7 || failure == 8 || failure == 11 || failure == 12)
                ASSERT_EQ(database_input_provider.trace.flushed, 0);
            ASSERT_EQ(database_input_provider.trace.created, 1);
            ASSERT_EQ(database_input_provider.trace.task_released, 1);
            ASSERT_EQ(database_input_provider.trace.input_released, failure == 1 ? 0 : 1);
            if (failure == 0) {
                auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("database_input"));
                ASSERT_TRUE(output);
                DataFrame frame;
                ASSERT_EQ(output->Read(&frame), 0);
                auto batch = frame.ToArrow();
                ASSERT_TRUE(batch && batch->schema()->GetFieldIndex("database_value") == 0);
                ASSERT_EQ(std::static_pointer_cast<arrow::Int64Array>(batch->column(0))->Value(0), 42);
            }
        }
        for (const auto& sql : {"SELECT database_value FROM sqlite.local USING test.database_input",
                                "SELECT * FROM sqlite.local USING test.database_input WHERE database_value>0",
                                "SELECT * FROM sqlite.local.src USING test.database_input",
                                "SELECT * FROM sqlite.local USING test.database_input THEN test.database_input"}) {
            database_input_provider.trace = {};
            std::string response;
            ASSERT_TRUE(sql_classify("", MakeReq(sql), response) != error::OK);
            ASSERT_TRUE(exec("/scheduler/batch/execute", MakeReq(sql), response) != error::OK);
            ASSERT_EQ(database_input_provider.trace.created, 0);
        }
        database_input_provider.trace = {};
        database_input_provider.trace.failure = 13;
        auto gate = std::make_shared<DatabaseInputGate>();
        database_input_provider.trace.gate = gate;
        auto submit = FindRouteHandler(loader, "POST", "/scheduler/batch/submit");
        auto stop = FindRouteHandler(loader, "POST", "/scheduler/batch/stop");
        auto status = FindRouteHandler(loader, "POST", "/scheduler/batch/status");
        ASSERT_TRUE(submit && stop && status);
        std::string response;
        const std::string identity = "{\"runtime_task_id\":\"database-init-cancel\"}";
        const std::string request =
            "{\"runtime_task_id\":\"database-init-cancel\",\"sql_text\":\"SELECT * FROM sqlite.local USING "
            "test.database_input INTO dataframe.database_init_cancel\"}";
        ASSERT_EQ(submit("/scheduler/batch/submit", request, response), error::OK);
        {
            std::unique_lock<std::mutex> lock(gate->mutex);
            ASSERT_TRUE(gate->cv.wait_for(lock, std::chrono::seconds(3), [&] { return gate->entered; }));
        }
        ASSERT_EQ(stop("/scheduler/batch/stop", "{\"runtime_task_id\":\"database-init-cancel\",\"mode\":\"cancel\"}",
                       response),
                  error::OK);
        rapidjson::Document final;
        for (int attempt = 0; attempt < 200; ++attempt) {
            ASSERT_EQ(status("/scheduler/batch/status", identity, response), error::OK);
            final.Parse(response.c_str());
            ASSERT_TRUE(!final.HasParseError());
            if (std::string(final["status"].GetString()) == "cancelled") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ASSERT_EQ(std::string(final["status"].GetString()), "cancelled");
        ASSERT_EQ(database_input_provider.trace.created, 1);
        ASSERT_EQ(database_input_provider.trace.task_released, 1);
        ASSERT_EQ(database_input_provider.trace.input_released, 0);
        ASSERT_EQ(database_input_provider.trace.flushed, 0);
        database_input_provider.trace = {};
        std::puts("[PASS] database block input SQL, schema, initialization Cancel and same-task cleanup");
    }
    {
        std::string managed_rsp;
        ASSERT_EQ(
            stream_add("/channels/stream/add", MakePcapSourceAddRequest("managed_probe_source", pcap_ok), managed_rsp),
            error::OK);
        ASSERT_EQ(db->ExecuteSql("CREATE TABLE probe_sequence(value INTEGER)"), 0);
        ASSERT_EQ(db->ExecuteSql("CREATE TABLE probe_captured_len(value INTEGER)"), 0);
        const std::string probe = " FROM pcapfile.managed_probe_source USING test.managed_probe";
        const auto before_polls = capture_fixture.poll_capture_calls;
        for (const auto& sql : std::vector<std::string>{
                 "SELECT sequence" + probe + " INTO sqlite.local",
                 "SELECT sequence" + probe + " WITH report='fixed' INTO sqlite.local",
                 "SELECT sequence,sequence" + probe + " WITH report='packets' INTO sqlite.local",
                 "SELECT *" + probe + " WITH report='packets' WHERE missing > 1 INTO sqlite.local",
                 "SELECT * FROM capturetest.live USING test.managed_probe WITH report='packets' INTO dataframe.denied",
                 "SELECT sequence FROM pcapfile.managed_probe_source USING test.parameter_capture INTO sqlite.local"}) {
            ASSERT_EQ(sql_classify("", MakeReq(sql), managed_rsp), error::BAD_REQUEST);
            ASSERT_EQ(exec("", MakeReq(sql), managed_rsp), error::BAD_REQUEST);
        }
        ASSERT_EQ(capture_fixture.poll_capture_calls, before_polls);
        ASSERT_EQ(managed_trace.bind_calls, 0);
        ASSERT_EQ(managed_trace.process_calls, 0);
        ASSERT_EQ(parameter_capture_transform.create_calls, 0);
        ASSERT_EQ(QueryCount(db, "SELECT * FROM probe_sequence"), 0);
        ASSERT_EQ(QueryCount(db, "SELECT * FROM probe_captured_len"), 0);
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM pcapfile.managed_probe_source WHERE timestamp_ns >= 2000000000 "
                               "USING test.managed_probe INTO sqlite.local"),
                       managed_rsp),
                  error::OK);
        rapidjson::Document response;
        response.Parse(managed_rsp.c_str());
        ASSERT_TRUE(!response.HasParseError() && response.IsObject());
        ASSERT_EQ(std::string(response["status"].GetString()), "completed");
        ASSERT_EQ(response["rows"].GetInt64(), 2);
        ASSERT_TRUE(response.HasMember("result") && response["result"].IsObject());
        ASSERT_EQ(std::string(response["result"]["run_id"].GetString()), "probe-run");
        ASSERT_TRUE(!response.HasMember("data"));
        ASSERT_EQ(managed_trace.bind_calls, 1);
        ASSERT_EQ(managed_trace.open_calls, 1);
        ASSERT_TRUE(managed_trace.process_calls > 0);
        ASSERT_EQ(managed_trace.input_rows, 1);
        ASSERT_EQ(managed_trace.flush_calls, 1);
        ASSERT_EQ(managed_trace.release_calls, 1);
        ASSERT_TRUE(managed_trace.channel_alive_at_release);
        ASSERT_EQ(managed_trace.database_release_rc, EBUSY);
        ASSERT_EQ(managed_trace.target, "sqlite.local");
        for (const auto& predicate : {"", " WHERE captured_len < 0"}) {
            managed_trace = {};
            const auto sql = "SELECT sequence" + probe + " WITH report='packets'" + predicate + " INTO sqlite.local";
            ASSERT_EQ(sql_classify("", MakeReq(sql), managed_rsp), error::OK);
            ASSERT_EQ(managed_trace.bind_calls, 0);
            ASSERT_EQ(exec("", MakeReq(sql), managed_rsp), error::OK);
            ASSERT_EQ(managed_trace.open_calls, 1);
            ASSERT_EQ(managed_trace.input_rows, 2);
        }
        for (const auto* field : {"sequence", "captured_len"}) {
            const auto table = std::string("probe_") + field;
            ASSERT_EQ(QueryCount(db, "SELECT * FROM " + table), 5);
            ASSERT_EQ(QueryCount(db, "SELECT value FROM " + table + " WHERE rowid IN (2,3) EXCEPT SELECT value FROM " +
                                         table + " WHERE rowid IN (4,5)"),
                      0);
        }
        ASSERT_EQ(
            stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest("managed_probe_source"), managed_rsp),
            error::OK);
    }
    ASSERT_TRUE(stream_reset != nullptr);
    ASSERT_TRUE(stream_definitions_query != nullptr);
    ASSERT_TRUE(sql_classify != nullptr);
    ASSERT_TRUE(upload != nullptr);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_TRUE(activate != nullptr);
    ASSERT_TRUE(deactivate != nullptr);
    ASSERT_TRUE(delete_operator != nullptr);
    ASSERT_TRUE(upsert_batch != nullptr);
    std::puts("[INFO] execute handler ready");

    // npm-offline-import T5.5: real pcapfile provider -> Scheduler -> block operator.
    {
        const std::string channel_name = "scheduler_pcap_ok";
        std::string rsp;
        ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(channel_name, pcap_ok), rsp), error::OK);

        pcap_protocol.Reset();
        block_operator.Reset();
        const std::string sql = "SELECT * FROM pcapfile." + channel_name + " USING test.packet_counter";
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(sql), rsp), error::OK);
        ASSERT_TRUE(rsp.find("BLOCK_STREAM_NOT_IMPLEMENTED") == std::string::npos);
        rapidjson::Document completed;
        completed.Parse(rsp.c_str());
        ASSERT_TRUE(!completed.HasParseError() && completed.IsObject());
        ASSERT_TRUE(completed.HasMember("status") && completed["status"].IsString());
        ASSERT_EQ(std::string(completed["status"].GetString()), "completed");
        ASSERT_TRUE(completed.HasMember("rows") && completed["rows"].IsInt64());
        ASSERT_EQ(completed["rows"].GetInt64(), 2);
        ASSERT_TRUE(completed.HasMember("result_row_count") && completed["result_row_count"].IsInt64());
        ASSERT_EQ(completed["result_row_count"].GetInt64(), 2);
        ASSERT_EQ(pcap_protocol.layer_calls, 2);
        ASSERT_EQ(block_operator.init_calls, 1);
        ASSERT_EQ(block_operator.schema_calls, 1);
        ASSERT_TRUE(block_operator.schema_matches_packet);
        ASSERT_EQ(block_operator.process_calls, 2);
        ASSERT_EQ(block_operator.flush_calls, 1);
        ASSERT_EQ(block_operator.rows_seen, 2);
        ASSERT_EQ(block_operator.sequences, std::vector<uint64_t>({0, 1}));
        ASSERT_EQ(block_operator.raw_packets,
                  std::vector<std::string>({std::string("\x01\x02\x03\x04", 4), std::string("\x05\x06\x07\x08", 4)}));

        // npm-basic-parameters T0.2: direct SQL decodes the literal once and Scheduler
        // wraps the exact decoded value as a JSON string for the operator task.
        parameter_capture_transform.Reset();
        const std::string expected_parameters =
            R"JSON({"schema_version":1,"future":{"text":"a,b; WITH INTO","owner":"O'Brien"}})JSON";
        const std::string parameter_dataframe = "scheduler_parameter_transport";
        const std::string parameter_sql =
            "SELECT * FROM pcapfile." + channel_name +
            " USING test.parameter_capture WITH "
            R"SQL(parameters='{"schema_version":1,"future":{"text":"a,b; WITH INTO","owner":"O''Brien"}}',)SQL"
            "mode=legacy" +
            " INTO dataframe." + parameter_dataframe;
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(parameter_sql), rsp), error::OK);
        ASSERT_TRUE(parameter_capture_transform.create_calls > 0);
        ASSERT_EQ(parameter_capture_transform.with_params.size(),
                  static_cast<std::size_t>(parameter_capture_transform.create_calls));
        for (const auto& encoded : parameter_capture_transform.with_params) {
            rapidjson::Document params;
            params.Parse(encoded.c_str());
            ASSERT_TRUE(!params.HasParseError() && params.IsObject());
            ASSERT_TRUE(params.HasMember("parameters") && params["parameters"].IsString());
            ASSERT_EQ(std::string(params["parameters"].GetString()), expected_parameters);
            ASSERT_TRUE(params.HasMember("mode") && params["mode"].IsString());
            ASSERT_EQ(std::string(params["mode"].GetString()), "legacy");
        }

        const int create_calls_before_duplicate = parameter_capture_transform.create_calls;
        const std::string duplicate_sql = "SELECT * FROM pcapfile." + channel_name +
                                          " USING test.parameter_capture WITH parameters='first',parameters='second'";
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(duplicate_sql), rsp), error::BAD_REQUEST);
        ASSERT_EQ(parameter_capture_transform.create_calls, create_calls_before_duplicate);
        ASSERT_EQ(registry->Unregister(parameter_dataframe.c_str()), 0);

        ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(channel_name), rsp), error::OK);
    }
    {
        // The sql_text entry uses SplitSqlText before the same parser/JSON transport path.
        const auto state = std::make_shared<ParameterCaptureStreamState>();
        std::string rsp;
        ASSERT_EQ(op_registry->Register("custom.parameter_capture_stream",
                                        [state]() -> IOperator* { return new ParameterCaptureStreamOperator(state); }),
                  0);
        ASSERT_EQ(upsert_batch("/operators/upsert_batch", R"JSON({
            "operators":[{
                "category":"custom",
                "name":"parameter_capture_stream",
                "type":"cpp",
                "source":"e2e",
                "description":"captures Scheduler WITH parameter JSON",
                "position":"DATA"
            }]
        })JSON",
                               rsp),
                  error::OK);
        ASSERT_EQ(activate("/operators/activate", R"JSON({"name":"custom.parameter_capture_stream"})JSON", rsp),
                  error::OK);
        ASSERT_EQ(
            stream_add("/channels/stream/add",
                       R"JSON({"type":"ring","name":"npm_parameter_in",)JSON"
                       R"JSON("options":{"ring_mode":"spsc","ring_size":256,"overflow":"drop","finite":false}})JSON",
                       rsp),
            error::OK);
        ASSERT_EQ(
            stream_add("/channels/stream/add",
                       R"JSON({"type":"ring","name":"npm_parameter_out",)JSON"
                       R"JSON("options":{"ring_mode":"spsc","ring_size":256,"overflow":"drop","finite":false}})JSON",
                       rsp),
            error::OK);
        const std::string stream_sql =
            "SELECT * FROM ring.npm_parameter_in "
            "USING custom.parameter_capture_stream WITH "
            R"SQL(parameters="{""schema_version"":1,""future"":{""text"":""stream;value""}}",)SQL"
            "mode=legacy INTO stream.npm_parameter_out;";
        ASSERT_EQ(stream_exec("/scheduler/stream/execute", MakeStreamReq(stream_sql), rsp), error::OK);
        const std::string task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!task_id.empty());
        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq(task_id), rsp), error::OK);
        rapidjson::Document identified;
        identified.Parse(MakeStreamReq(stream_sql).c_str());
        identified.AddMember("runtime_task_id", "durable_stream_identity", identified.GetAllocator());
        rapidjson::StringBuffer identified_body;
        rapidjson::Writer<rapidjson::StringBuffer> identified_writer(identified_body);
        identified.Accept(identified_writer);
        ASSERT_EQ(stream_exec("/scheduler/stream/execute", identified_body.GetString(), rsp), error::OK);
        ASSERT_EQ(ParseTaskId(rsp), "durable_stream_identity");
        ASSERT_EQ(stream_exec("/scheduler/stream/execute", identified_body.GetString(), rsp), error::CONFLICT);
        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq("durable_stream_identity"), rsp), error::OK);
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->block_init = true;
        }
        const std::string in_flight_body =
            std::string(identified_body.GetString())
                .replace(std::string(identified_body.GetString()).find("durable_stream_identity"),
                         std::string("durable_stream_identity").size(), "durable_stream_initializing");
        int submit_rc = error::INTERNAL_ERROR;
        std::string submit_reply;
        std::thread submitter(
            [&] { submit_rc = stream_exec("/scheduler/stream/execute", in_flight_body, submit_reply); });
        {
            std::unique_lock<std::mutex> lock(state->mutex);
            ASSERT_TRUE(state->cv.wait_for(lock, std::chrono::seconds(3), [&] { return state->init_entered; }));
        }
        ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq("durable_stream_initializing"), rsp),
                  error::UNAVAILABLE);
        ASSERT_EQ(stream_exec("/scheduler/stream/execute", in_flight_body, rsp), error::CONFLICT);
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->block_init = false;
            state->cv.notify_all();
        }
        submitter.join();
        ASSERT_EQ(submit_rc, error::OK);
        ASSERT_EQ(ParseTaskId(submit_reply), "durable_stream_initializing");
        ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq("durable_stream_initializing"), rsp),
                  error::OK);
        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq("durable_stream_initializing"), rsp), error::OK);
        const auto captured = state->Snapshot();
        ASSERT_TRUE(!captured.empty());
        for (const auto& encoded : captured) {
            rapidjson::Document params;
            params.Parse(encoded.c_str());
            ASSERT_TRUE(!params.HasParseError() && params.IsObject());
            ASSERT_EQ(std::string(params["parameters"].GetString()),
                      R"JSON({"schema_version":1,"future":{"text":"stream;value"}})JSON");
            ASSERT_EQ(std::string(params["mode"].GetString()), "legacy");
        }

        state->Clear();
        const std::string duplicate_stream_sql =
            "SELECT * FROM ring.npm_parameter_in USING custom.parameter_capture_stream "
            "WITH parameters='first',parameters='second' INTO stream.npm_parameter_out;";
        ASSERT_EQ(stream_exec("/scheduler/stream/execute", MakeStreamReq(duplicate_stream_sql), rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(state->Snapshot().empty());
        ASSERT_EQ(stream_remove("/channels/stream/remove", R"JSON({"type":"ring","name":"npm_parameter_in"})JSON", rsp),
                  error::OK);
        ASSERT_EQ(
            stream_remove("/channels/stream/remove", R"JSON({"type":"ring","name":"npm_parameter_out"})JSON", rsp),
            error::OK);
    }
    std::puts("[PASS] npm-basic-parameters SQL transport contract");
    {
        const std::string channel_name = "scheduler_pcap_dataframe";
        const std::string dataframe_name = "scheduler_pcap_dataframe";
        std::string rsp;
        ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(channel_name, pcap_ok), rsp), error::OK);

        pcap_protocol.Reset();
        const std::string sql = "SELECT * FROM pcapfile." + channel_name +
                                " WHERE timestamp_ns >= TIMESTAMP '1970-01-01T00:00:02Z'"
                                " INTO dataframe." +
                                dataframe_name;
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(sql), rsp), error::OK);
        rapidjson::Document completed;
        completed.Parse(rsp.c_str());
        ASSERT_TRUE(!completed.HasParseError() && completed.IsObject());
        ASSERT_EQ(completed.MemberCount(), rapidjson::SizeType(7));
        ASSERT_TRUE(completed["semantic_context"].IsObject());
        ASSERT_EQ(completed["result_columns"].Size(), rapidjson::SizeType(26));
        ASSERT_EQ(completed["result_col_count"].GetInt(), 26);
        ASSERT_TRUE(!completed.HasMember("data"));
        ASSERT_TRUE(completed.HasMember("status") && completed["status"].IsString());
        ASSERT_EQ(std::string(completed["status"].GetString()), "completed");
        ASSERT_TRUE(completed.HasMember("rows") && completed["rows"].IsInt64());
        ASSERT_EQ(completed["rows"].GetInt64(), 1);
        ASSERT_TRUE(completed.HasMember("result_row_count") && completed["result_row_count"].IsInt64());
        ASSERT_EQ(completed["result_row_count"].GetInt64(), 1);
        ASSERT_TRUE(completed.HasMember("result_target") && completed["result_target"].IsString());
        ASSERT_EQ(std::string(completed["result_target"].GetString()), "dataframe." + dataframe_name);
        ASSERT_EQ(pcap_protocol.layer_calls, 1);

        auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(dataframe_name.c_str()));
        ASSERT_TRUE(output != nullptr);
        DataFrame packets;
        ASSERT_EQ(output->Read(&packets), 0);
        const auto packet_batch = packets.ToArrow();
        ASSERT_TRUE(packet_batch != nullptr);
        ASSERT_EQ(packet_batch->num_rows(), 1);
        ASSERT_TRUE(packet_batch->schema()->Equals(packet::PacketSchema(), true));
        auto sequence = std::dynamic_pointer_cast<arrow::UInt64Array>(packet_batch->GetColumnByName("sequence"));
        auto raw_data = std::dynamic_pointer_cast<arrow::BinaryArray>(packet_batch->GetColumnByName("raw_data"));
        ASSERT_TRUE(sequence != nullptr && raw_data != nullptr);
        ASSERT_EQ(sequence->Value(0), 1);
        ASSERT_EQ(std::string(raw_data->GetView(0)), std::string("\x05\x06\x07\x08", 4));

        ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(channel_name), rsp), error::OK);
        ASSERT_EQ(registry->Unregister(dataframe_name.c_str()), 0);
    }
    // npm-offline-filter T5.1: real capture pushed/residual equivalence.
    {
        const auto verify_capture = [&](const std::string& channel_name, const std::filesystem::path& capture_path,
                                        const char* format, const std::string& timestamp_filter,
                                        int64_t expected_timestamp_ns, const std::string& expected_raw) {
            std::string response;
            ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(channel_name, capture_path, format),
                                 response),
                      error::OK);

            const std::string partial_filter = timestamp_filter + " AND raw_data IS NOT NULL";
            pcap_protocol.Reset();
            const auto pushed =
                ExecuteCaptureFilter(exec, registry, channel_name, channel_name + "_pushed", partial_filter);
            ASSERT_EQ(pcap_protocol.layer_calls, 1);
            ASSERT_EQ(pcap_protocol.identify_calls, 0);

            pcap_protocol.Reset();
            const auto residual = ExecuteCaptureFilter(exec, registry, channel_name, channel_name + "_residual",
                                                       "NOT (NOT (" + partial_filter + "))");
            ASSERT_EQ(pcap_protocol.layer_calls, 3);
            ASSERT_EQ(pcap_protocol.identify_calls, 0);

            AssertCaptureFilterSnapshotEqual(pushed, residual);
            ASSERT_EQ(pushed.timestamps_ns, std::vector<int64_t>({expected_timestamp_ns}));
            ASSERT_EQ(pushed.sequences, std::vector<uint64_t>({1}));
            ASSERT_EQ(pushed.raw_packets, std::vector<std::string>({expected_raw}));

            ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(channel_name), response),
                      error::OK);
        };

        verify_capture("scheduler_filter_micro", pcap_micro, "pcap",
                       "timestamp_ns >= TIMESTAMP '1970-01-01T00:00:01.250000Z' AND "
                       "timestamp_ns < TIMESTAMP '1970-01-01T00:00:01.250001Z'",
                       1250000000LL, std::string("\x32\x32\x32\x32", 4));
        verify_capture("scheduler_filter_nano", pcap_nano, "pcap",
                       "timestamp_ns = TIMESTAMP '1970-01-01T00:00:01.123456789Z'", 1123456789LL,
                       std::string("\x42\x42\x42\x42", 4));
        verify_capture("scheduler_filter_pcapng", pcapng_offset, "pcapng",
                       "timestamp_ns = TIMESTAMP '1970-01-01T00:00:01.123456789Z'", 1123456789LL,
                       std::string("\x52\x52\x52\x52", 4));
    }
    std::puts("[PASS] npm-offline-filter real capture pushed/residual E2E");

    {
        const std::string channel_name = "scheduler_pcap_transform";
        const std::string dataframe_name = "scheduler_pcap_transform";
        std::string rsp;
        ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(channel_name, pcap_ok), rsp), error::OK);

        pcap_protocol.Reset();
        packet_transform.Reset();
        passthrough_transform.Reset();
        const std::string invalid_domain_filter_sql = "SELECT * FROM pcapfile." + channel_name +
                                                      " WHERE port(70000)"
                                                      " USING test.packet_to_protocol";
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(invalid_domain_filter_sql), rsp), error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("source-stage filter domain resolution failed") != std::string::npos);
        ASSERT_EQ(packet_transform.create_calls, 0);

        const std::string malformed_source_filter_sql = "SELECT * FROM pcapfile." + channel_name +
                                                        " WHERE ipv4 & tcp"
                                                        " USING test.packet_to_protocol"
                                                        " THEN test.protocol_passthrough";
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(malformed_source_filter_sql), rsp), error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("source-stage filter syntax failed") != std::string::npos);
        ASSERT_EQ(packet_transform.create_calls, 0);
        ASSERT_EQ(passthrough_transform.create_calls, 0);

        const std::string malformed_operator_filter_sql = "SELECT * FROM pcapfile." + channel_name +
                                                          " WHERE captured_len >= 4"
                                                          " USING test.packet_to_protocol WHERE protocol == 'HTTP'"
                                                          " THEN test.protocol_passthrough";
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(malformed_operator_filter_sql), rsp), error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("operator-stage filter syntax failed") != std::string::npos);
        ASSERT_EQ(packet_transform.create_calls, 0);
        ASSERT_EQ(passthrough_transform.create_calls, 0);

        const std::string sql = "SELECT * FROM pcapfile." + channel_name +
                                " WHERE captured_len >= 4"
                                " USING test.packet_to_protocol WITH mode=decode"
                                " WHERE sequence >= 1 AND protocol != 'DROP'"
                                " THEN test.protocol_passthrough WITH mode=pass"
                                " WHERE protocol = 'HTTP'"
                                " INTO dataframe." +
                                dataframe_name;
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(sql), rsp), error::OK);

        rapidjson::Document completed;
        completed.Parse(rsp.c_str());
        ASSERT_TRUE(!completed.HasParseError() && completed.IsObject());
        ASSERT_EQ(completed.MemberCount(), rapidjson::SizeType(7));
        ASSERT_TRUE(completed["semantic_context"].IsObject());
        ASSERT_TRUE(completed["result_columns"].IsArray());
        ASSERT_TRUE(completed["contract_checks"].IsArray());
        ASSERT_EQ(completed["contract_checks"].Size(), rapidjson::SizeType(2));
        for (const auto& check : completed["contract_checks"].GetArray()) {
            ASSERT_EQ(std::string(check["state"].GetString()), "undetermined");
            ASSERT_EQ(std::string(check["output_check"].GetString()), "not_observed");
        }
        ASSERT_TRUE(!completed.HasMember("data"));
        ASSERT_TRUE(completed.HasMember("status") && completed["status"].IsString());
        ASSERT_EQ(std::string(completed["status"].GetString()), "completed");
        ASSERT_TRUE(completed.HasMember("rows") && completed["rows"].IsInt64());
        ASSERT_EQ(completed["rows"].GetInt64(), 1);
        ASSERT_TRUE(completed.HasMember("result_row_count") && completed["result_row_count"].IsInt64());
        ASSERT_EQ(completed["result_row_count"].GetInt64(), 1);
        ASSERT_TRUE(completed.HasMember("result_target") && completed["result_target"].IsString());
        ASSERT_EQ(std::string(completed["result_target"].GetString()), "dataframe." + dataframe_name);
        ASSERT_EQ(pcap_protocol.layer_calls, 2);

        auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(dataframe_name.c_str()));
        ASSERT_TRUE(output != nullptr);
        DataFrame result;
        ASSERT_EQ(output->Read(&result), 0);
        auto result_batch = result.ToArrow();
        ASSERT_TRUE(result_batch != nullptr);
        ASSERT_EQ(result_batch->num_rows(), 1);
        ASSERT_TRUE(result_batch->schema()->Equals(*SchedulerE2eTransformSchema(), true));
        auto sequence = std::dynamic_pointer_cast<arrow::UInt64Array>(result_batch->GetColumnByName("sequence"));
        auto captured_len =
            std::dynamic_pointer_cast<arrow::UInt32Array>(result_batch->GetColumnByName("captured_len"));
        auto protocol = std::dynamic_pointer_cast<arrow::StringArray>(result_batch->GetColumnByName("protocol"));
        ASSERT_TRUE(sequence != nullptr && captured_len != nullptr && protocol != nullptr);
        ASSERT_EQ(sequence->Value(0), 1);
        ASSERT_EQ(captured_len->Value(0), 4);
        ASSERT_EQ(protocol->GetString(0), "HTTP");

        const auto verify_provider = [](const SchedulerE2eTransformProvider& provider, const std::string& expected_mode,
                                        const std::vector<int64_t>& execution_input_rows) {
            ASSERT_EQ(provider.create_calls, 2);
            ASSERT_EQ(provider.release_calls, 2);
            ASSERT_EQ(provider.live_tasks, 0);
            ASSERT_EQ(provider.task_ids.size(), 2u);
            ASSERT_TRUE(provider.task_ids[0] != provider.task_ids[1]);
            ASSERT_EQ(provider.with_params.size(), 2u);
            ASSERT_TRUE(provider.with_params[0].find(expected_mode) != std::string::npos);
            ASSERT_TRUE(provider.with_params[1].find(expected_mode) != std::string::npos);
            ASSERT_EQ(provider.pushed_plans,
                      std::vector<std::string>({kEmptyCanonicalFilterPlan, kEmptyCanonicalFilterPlan}));
            ASSERT_EQ(provider.released.size(), 2u);
            ASSERT_EQ(provider.released[0].open_calls, 1);
            ASSERT_EQ(provider.released[0].process_calls, 0);
            ASSERT_EQ(provider.released[0].flush_calls, 0);
            ASSERT_EQ(provider.released[0].cancel_calls, 1);
            ASSERT_TRUE(provider.released[0].input_schema_matched);
            ASSERT_EQ(provider.released[1].open_calls, 1);
            ASSERT_EQ(provider.released[1].process_calls, 2);
            ASSERT_EQ(provider.released[1].flush_calls, 1);
            ASSERT_EQ(provider.released[1].cancel_calls, 0);
            ASSERT_EQ(provider.released[1].input_rows, execution_input_rows);
            ASSERT_TRUE(provider.released[1].input_schema_matched);
        };
        verify_provider(packet_transform, "decode", {1, 1});
        verify_provider(passthrough_transform, "pass", {0, 1});

        ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(channel_name), rsp), error::OK);
        ASSERT_EQ(registry->Unregister(dataframe_name.c_str()), 0);
    }
    // npm-basic-operator-plugin-lifecycle T4.4: API lifecycle and real SQL.
    {
        const std::string channel_name = "scheduler_npm_basic";
        const std::string dataframe_name = "scheduler_npm_basic";
        const std::string plugin_filename = "libflowsql_npm_basic.so";
        std::string rsp;
        ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(channel_name, pcap_npm_basic), rsp),
                  error::OK);

        const std::string input_namespace = "pcapfile." + channel_name;
        const auto make_npm_sql = [&](const std::string& destination) {
            return "SELECT * FROM " + input_namespace + " USING npm.basic WITH input_namespace='" + input_namespace +
                   "',source_domains='0:77',observing='basic_ipv4' INTO dataframe." + destination;
        };
        const auto make_npm_session_sql = [&](const std::string& destination) {
            return "SELECT * FROM " + input_namespace + " USING npm.basic WITH input_namespace='" + input_namespace +
                   "',source_domains='0:77',features='basic,session',observing='session_ipv4'"
                   " WHERE rate_status = 'insufficient_span' INTO dataframe." +
                   destination;
        };
        const auto make_npm_parameters_sql = [&](const std::string& destination, const std::string& parameters) {
            return "SELECT * FROM " + input_namespace + " USING npm.basic WITH input_namespace='" + input_namespace +
                   "',source_domains='0:77',observing='basic_ipv4',parameters='" + parameters + "' INTO dataframe." +
                   destination;
        };
        const auto make_npm_session_parameters_sql = [&](const std::string& destination,
                                                         const std::string& parameters) {
            return "SELECT * FROM " + input_namespace + " USING npm.basic WITH input_namespace='" + input_namespace +
                   "',source_domains='0:77',features='basic,session',observing='session_ipv4',parameters='" +
                   parameters + "' WHERE rate_status = 'insufficient_span' INTO dataframe." + destination;
        };
        const auto assert_npm_unavailable = [&](const std::string& destination) {
            const int rc = exec("/scheduler/batch/execute", MakeReq(make_npm_sql(destination)), rsp);
            ASSERT_TRUE(rc != error::OK);
            ASSERT_TRUE(rsp.find("npm.basic") != std::string::npos);
            ASSERT_TRUE(rsp.find("not found") != std::string::npos);
            ASSERT_TRUE(registry->Get(destination.c_str()) == nullptr);
        };
        assert_npm_unavailable("npm_before_activation");

        const auto make_upload_request = [&](const std::filesystem::path& tmp_path) {
            rapidjson::StringBuffer buffer;
            rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
            writer.StartObject();
            writer.Key("type");
            writer.String("cpp");
            writer.Key("filename");
            writer.String(plugin_filename.c_str());
            writer.Key("tmp_path");
            writer.String(tmp_path.string().c_str());
            writer.EndObject();
            return std::string(buffer.GetString());
        };

        const std::filesystem::path bad_upload =
            std::filesystem::temp_directory_path() / ("flowsql_bad_npm_basic_ipv4_" + suffix + ".so");
        WriteSchedulerE2eBinary(bad_upload, {0x7f, 'B', 'A', 'D'});
        ASSERT_EQ(upload("/operators/upload", make_upload_request(bad_upload), rsp), error::OK);
        rapidjson::Document bad_uploaded;
        bad_uploaded.Parse(rsp.c_str());
        ASSERT_TRUE(!bad_uploaded.HasParseError() && bad_uploaded.IsObject());
        ASSERT_TRUE(bad_uploaded.HasMember("plugin_id") && bad_uploaded["plugin_id"].IsString());
        const std::string bad_plugin_id = bad_uploaded["plugin_id"].GetString();
        const std::string bad_plugin_request = "{\"type\":\"cpp\",\"plugin_id\":\"" + bad_plugin_id + "\"}";
        ASSERT_EQ(activate("/operators/activate", bad_plugin_request, rsp), error::BAD_REQUEST);
        ASSERT_EQ(detail("/operators/detail", bad_plugin_request, rsp), error::OK);
        rapidjson::Document bad_detail;
        bad_detail.Parse(rsp.c_str());
        ASSERT_TRUE(!bad_detail.HasParseError() && bad_detail.IsObject());
        ASSERT_EQ(std::string(bad_detail["plugin"]["status"].GetString()), "broken");
        ASSERT_EQ(delete_operator("/operators/delete", bad_plugin_request, rsp), error::OK);
        ASSERT_EQ(detail("/operators/detail", bad_plugin_request, rsp), error::NOT_FOUND);

        const std::filesystem::path good_upload =
            std::filesystem::temp_directory_path() / ("flowsql_good_npm_basic_ipv4_" + suffix + ".so");
        std::error_code copy_error;
        std::filesystem::copy_file(FLOWSQL_NPM_BASIC_PLUGIN_PATH, good_upload,
                                   std::filesystem::copy_options::overwrite_existing, copy_error);
        ASSERT_TRUE(!copy_error);
        ASSERT_EQ(upload("/operators/upload", make_upload_request(good_upload), rsp), error::OK);
        rapidjson::Document uploaded;
        uploaded.Parse(rsp.c_str());
        ASSERT_TRUE(!uploaded.HasParseError() && uploaded.IsObject());
        ASSERT_TRUE(uploaded.HasMember("plugin_id") && uploaded["plugin_id"].IsString());
        ASSERT_EQ(std::string(uploaded["status"].GetString()), "uploaded");
        const std::string plugin_id = uploaded["plugin_id"].GetString();
        ASSERT_TRUE(plugin_id != bad_plugin_id);
        const std::string plugin_request = "{\"type\":\"cpp\",\"plugin_id\":\"" + plugin_id + "\"}";

        ASSERT_EQ(activate("/operators/activate", plugin_request, rsp), error::OK);
        rapidjson::Document activated;
        activated.Parse(rsp.c_str());
        ASSERT_TRUE(!activated.HasParseError() && activated.IsObject());
        ASSERT_EQ(activated["abi_version"].GetInt(), 2);
        ASSERT_EQ(activated["operator_count"].GetInt(), 1);
        ASSERT_TRUE(activated["operators"].IsArray());
        ASSERT_EQ(activated["operators"].Size(), rapidjson::SizeType(1));
        ASSERT_EQ(std::string(activated["operators"][0].GetString()), "npm.basic");

        ASSERT_EQ(detail("/operators/detail", plugin_request, rsp), error::OK);
        rapidjson::Document activated_detail;
        activated_detail.Parse(rsp.c_str());
        ASSERT_TRUE(!activated_detail.HasParseError() && activated_detail.IsObject());
        const auto& plugin_detail = activated_detail["plugin"];
        ASSERT_EQ(std::string(plugin_detail["status"].GetString()), "activated");
        ASSERT_EQ(plugin_detail["operator_count"].GetInt(), 1);
        ASSERT_TRUE(plugin_detail["operators"].IsArray());
        ASSERT_EQ(std::string(plugin_detail["operators"][0].GetString()), "npm.basic");
        ASSERT_TRUE(plugin_detail["operator_details"].IsArray());
        ASSERT_EQ(plugin_detail["operator_details"].Size(), rapidjson::SizeType(1));
        const auto& npm_detail = plugin_detail["operator_details"][0];
        ASSERT_EQ(std::string(npm_detail["name"].GetString()), "npm.basic");
        ASSERT_EQ(std::string(npm_detail["contract"].GetString()), "block_transform");

        const std::string realtime_without_capture =
            "SELECT * FROM " + input_namespace +
            R"JSON( USING npm.basic WITH parameters='{"schema_version":1,"core":{"run_mode":"realtime"}}',source_domains='0:77',observing='basic_ipv4' INTO dataframe.npm_realtime_no_capture)JSON";
        ASSERT_TRUE(exec("/scheduler/batch/execute", MakeReq(realtime_without_capture), rsp) != error::OK);
        ASSERT_TRUE(rsp.find("run_mode conflicts with bound source capabilities") != std::string::npos);

        const auto read_frame = [&](const std::string& name) {
            auto channel = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(name.c_str()));
            ASSERT_TRUE(channel != nullptr);
            DataFrame frame;
            ASSERT_EQ(channel->Read(&frame), 0);
            auto batch = frame.ToArrow();
            ASSERT_TRUE(batch != nullptr);
            ASSERT_EQ(registry->Unregister(name.c_str()), 0);
            return batch;
        };
        const auto query_history = [&](const std::string& run_id, const std::string& destination) {
            ASSERT_EQ(exec("/scheduler/batch/execute",
                           MakeReq("SELECT * FROM sqlite.local.npm_basic_ipv4_history WHERE __npm_run_id='" + run_id +
                                   "' ORDER BY revision INTO dataframe." + destination),
                           rsp),
                      error::OK);
            return read_frame(destination);
        };
        const auto run_managed = [&](const std::string& sql) {
            const int rc = exec("/scheduler/batch/execute", MakeReq(sql), rsp);
            if (rc != error::OK) std::printf("[INFO] periodic managed SQL response=%s\n", rsp.c_str());
            ASSERT_EQ(rc, error::OK);
            rapidjson::Document result;
            result.Parse(rsp.c_str());
            ASSERT_TRUE(result.HasMember("result") && result["result"].HasMember("run_id"));
            return std::string(result["result"]["run_id"].GetString());
        };
        const std::string live_base =
            R"JSON(SELECT * FROM capturetest.live USING npm.basic WITH input_namespace='periodic-equivalence',source_domains='7:77',parameters='{"schema_version":1,"core":{"output_interval_ns":10000000,"out_of_order_tolerance_ns":0}}')JSON";
        // Supply a valid observation selection so these cases reach the continuous-output boundary.
        const std::string unmanaged = live_base + ",observing='basic_ipv4'";
        const auto policy_polls = capture_fixture.poll_capture_calls;
        ASSERT_EQ(QueryCount(db, "SELECT name FROM sqlite_master WHERE name LIKE 'npm_%'"), 0);
        auto check_policy = [&](const std::string& sql, int expected, int execute_error = error::BAD_REQUEST) {
            auto request = MakeReq(sql);
            ASSERT_EQ(sql_classify("", request, rsp), expected);
            request.insert(request.size() - 1, R"(,"require_continuous":true)");
            ASSERT_EQ(sql_classify("", request, rsp), expected);
            if (expected == error::OK) {
                dataset::Json plan;
                plan.Parse(rsp.c_str());
                ASSERT_TRUE(plan["continuous"].GetBool() && plan["requires_async"].GetBool());
            } else {
                const int rc = exec("/scheduler/batch/execute", MakeReq(sql), rsp);
                ASSERT_EQ(rc, execute_error);
                if (rc == error::UNPROCESSABLE_ENTITY) {
                    ASSERT_TRUE(rsp.find("CONTRACT_INCOMPATIBLE") != std::string::npos);
                    ASSERT_TRUE(rsp.find("/parameters/observing") != std::string::npos);
                }
            }
        };
        check_policy(live_base + " INTO sqlite.local", error::OK);
        check_policy(unmanaged + " WHERE session_id > 0 INTO sqlite.local", error::OK);
        check_policy(live_base + ",observing='session_ipv4' INTO sqlite.local", error::BAD_REQUEST,
                     error::UNPROCESSABLE_ENTITY);
        for (const auto& sql : {unmanaged, unmanaged + " INTO dataframe.npm_live_rejected",
                                unmanaged + " THEN test.parameter_capture INTO dataframe.npm_chain_rejected",
                                unmanaged + " INTO sqlite.local.table_name", unmanaged + " INTO sqlite.missing",
                                live_base + " WHERE session_id > 0 INTO sqlite.local",
                                unmanaged + " WHERE unknown_field > 0 INTO sqlite.local",
                                "SELECT unknown_field" + unmanaged.substr(8) + " INTO sqlite.local"}) {
            check_policy(sql, error::BAD_REQUEST);
        }
        ASSERT_EQ(capture_fixture.poll_capture_calls, policy_polls);
        ASSERT_EQ(QueryCount(db, "SELECT name FROM sqlite_master WHERE name LIKE 'npm_%'"), 0);
        ASSERT_TRUE(
            exec(
                "/scheduler/batch/execute",
                MakeReq(
                    R"JSON(SELECT * FROM capturetest.live USING npm.basic WITH parameters='{"schema_version":1,"core":{"run_mode":"offline"}}' INTO sqlite.local)JSON"),
                rsp) != error::OK);
        ASSERT_TRUE(rsp.find("run_mode conflicts with bound source capabilities") != std::string::npos);

        constexpr int64_t periodic_interval = 10'000'000;
        capture_fixture.timeline = {1'000'000'001, 1'010'000'000, 1'020'000'001, 1'030'000'001};
        const auto periodic_path = data_dir / "periodic-equivalence.pcap";
        const auto periodic_packet = MakeSchedulerE2eHttp1Packet(false, 0x10, 100, 0, "");
        std::vector<SchedulerE2eCaptureRecord> periodic_records;
        for (const auto time : capture_fixture.timeline)
            periodic_records.push_back({static_cast<uint32_t>(time / 1'000'000'000),
                                        static_cast<uint32_t>(time % 1'000'000'000), periodic_packet});
        WriteSchedulerE2eBinary(periodic_path, MakeSchedulerE2eClassicCapture(true, periodic_records));
        const auto normalized = [&](const std::shared_ptr<arrow::RecordBatch>& batch) {
            std::vector<std::vector<std::string>> rows;
            for (int64_t row = 0; row < batch->num_rows(); ++row) {
                std::vector<std::string> values;
                for (const char* field : {"session_id",
                                          "observation_domain_id",
                                          "revision",
                                          "period_start_ns",
                                          "period_end_ns",
                                          "period_complete",
                                          "is_final",
                                          "first_ns",
                                          "last_ns",
                                          "packets_ab",
                                          "packets_ba",
                                          "wire_bytes_ab",
                                          "wire_bytes_ba",
                                          "wire_bytes_total",
                                          "interval_packets_ab",
                                          "interval_packets_ba",
                                          "interval_wire_bytes_ab",
                                          "interval_wire_bytes_ba",
                                          "interval_wire_bytes_total",
                                          "primary_label_id",
                                          "end_reason"}) {
                    auto column = batch->GetColumnByName(field);
                    ASSERT_TRUE(column != nullptr);
                    auto scalar = column->GetScalar(row).ValueOrDie();
                    std::string value = scalar->is_valid ? scalar->ToString() : "NULL";
                    if (value == "true") value = "1";
                    if (value == "false") value = "0";
                    values.push_back(value);
                }
                rows.push_back(std::move(values));
            }
            return rows;
        };
        std::vector<std::vector<std::string>> reference;
        for (const auto playback : {"fast", "timestamp"}) {
            for (const int batch_size : {1, 4}) {
                const std::string name = std::string("npm_periodic_") + playback + std::to_string(batch_size);
                auto request = MakePcapSourceAddRequest(name, periodic_path);
                rapidjson::Document add_request;
                add_request.Parse(request.c_str());
                add_request["options"]["batch_packets"].SetInt(batch_size);
                add_request["options"].AddMember("replay_mode", rapidjson::Value(playback, add_request.GetAllocator()),
                                                 add_request.GetAllocator());
                rapidjson::StringBuffer encoded;
                rapidjson::Writer<rapidjson::StringBuffer> writer(encoded);
                add_request.Accept(writer);
                ASSERT_EQ(stream_add("/channels/stream/add", encoded.GetString(), rsp), error::OK);
                const std::string sql =
                    "SELECT * FROM pcapfile." + name +
                    R"JSON( USING npm.basic WITH input_namespace='periodic-equivalence',source_domains='0:77',observing='basic_ipv4',parameters='{"schema_version":1,"core":{"output_interval_ns":10000000,"out_of_order_tolerance_ns":0}}' INTO dataframe.)JSON" +
                    name;
                ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(sql), rsp), error::OK);
                auto batch = read_frame(name);
                AssertSchedulerE2eNpmBasicSchema(batch->schema());
                ASSERT_EQ(batch->num_rows(), 4);
                if (reference.empty())
                    reference = normalized(batch);
                else
                    ASSERT_TRUE(normalized(batch) == reference);
                ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(name), rsp), error::OK);
            }
        }
        for (const int batch_size : {1, 4}) {
            capture_fixture.batch_size = batch_size;
            const auto run_id = run_managed(live_base + " INTO sqlite.local");
            const auto history = query_history(run_id, "npm_live_periodic_history");
            ASSERT_EQ(history->num_rows(), 4);
            ASSERT_TRUE(normalized(history) == reference);
        }
        capture_fixture.batch_size = 1;

        const std::string late_channel = "npm_late_diagnostic";
        const auto late_path = data_dir / "npm-late-diagnostic.pcap";
        WriteSchedulerE2eBinary(late_path, MakeSchedulerE2eClassicCapture(
                                               true, {{0, 20'000'000, periodic_packet}, {0, 1, periodic_packet}}));
        ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(late_channel, late_path), rsp),
                  error::OK);
        ASSERT_EQ(
            exec(
                "/scheduler/batch/execute",
                MakeReq(
                    "SELECT * FROM pcapfile." + late_channel +
                    R"JSON( USING npm.basic WITH source_domains='0:77',parameters='{"schema_version":1,"core":{"output_interval_ns":10000000,"out_of_order_tolerance_ns":0}}' INTO sqlite.local)JSON"),
                rsp),
            error::INTERNAL_ERROR);
        ASSERT_TRUE(rsp.find("late npm.basic packet") != std::string::npos);
        ASSERT_TRUE(rsp.find("source=0") != std::string::npos);
        ASSERT_TRUE(rsp.find("timestamp_ns=1") != std::string::npos);
        ASSERT_TRUE(rsp.find("closed_boundary_ns=20000000") != std::string::npos);
        ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(late_channel), rsp), error::OK);

        const auto submit_batch = FindRouteHandler(loader, "POST", "/scheduler/batch/submit");
        const auto status_batch = FindRouteHandler(loader, "POST", "/scheduler/batch/status");
        const auto stop_batch = FindRouteHandler(loader, "POST", "/scheduler/batch/stop");
        ASSERT_TRUE(submit_batch && status_batch && stop_batch);
        const auto create_job = FindRouteHandler(loader, "POST", "/tasks/jobs/create");
        const auto start_job = FindRouteHandler(loader, "POST", "/tasks/jobs/start");
        const auto stop_job = FindRouteHandler(loader, "POST", "/tasks/jobs/stop");
        const auto cancel_job = FindRouteHandler(loader, "POST", "/tasks/jobs/cancel");
        auto* task_store = static_cast<ITaskStore*>(loader->First(IID_TASK_STORE));
        ASSERT_TRUE(create_job && start_job && stop_job && cancel_job && task_store);
        capture_fixture.endless = true;
        for (const bool durable : {false, true})
            for (const bool cancel : {false, true}) {
                std::string task_id = cancel ? "npm-periodic-cancel" : "npm-periodic-stop";
                std::string job_id;
                rapidjson::Document request;
                request.SetObject();
                request.AddMember("runtime_task_id", rapidjson::Value(task_id.c_str(), request.GetAllocator()),
                                  request.GetAllocator());
                const auto sql = live_base + " INTO sqlite.local";
                request.AddMember("sql_text", rapidjson::Value(sql.c_str(), request.GetAllocator()),
                                  request.GetAllocator());
                rapidjson::StringBuffer submit_body;
                rapidjson::Writer<rapidjson::StringBuffer> submit_writer(submit_body);
                request.Accept(submit_writer);
                const int readers_before = capture_fixture.release_calls;
                const int blocks_before = capture_fixture.release_blocks;
                if (durable) {
                    dataset::Json definition(rapidjson::kObjectType);
                    dataset::Set(definition, "name", task_id, definition.GetAllocator());
                    dataset::Set(definition, "sql_text", sql, definition.GetAllocator());
                    ASSERT_EQ(create_job("", dataset::Encode(definition), rsp), error::OK);
                    dataset::Json saved;
                    saved.Parse(rsp.c_str());
                    job_id = dataset::Get(saved, "job_id");
                    ASSERT_EQ(start_job("", "{\"job_id\":\"" + job_id + "\",\"revision\":1}", rsp), error::OK);
                    saved.Parse(rsp.c_str());
                    task_id = dataset::Get(saved, "task_id");
                } else {
                    ASSERT_EQ(submit_batch("/scheduler/batch/submit", submit_body.GetString(), rsp), error::OK);
                }
                const std::string identity_body = "{\"runtime_task_id\":\"" + task_id + "\"}";
                std::string run_id;
                rapidjson::Document running;
                for (int attempt = 0; attempt < 500; ++attempt) {
                    ASSERT_EQ(status_batch("/scheduler/batch/status", identity_body, rsp), error::OK);
                    running.Parse(rsp.c_str());
                    ASSERT_TRUE(!running.HasParseError());
                    ASSERT_TRUE(std::string(running["status"].GetString()) != "failed");
                    if (running.HasMember("managed_result") && running["managed_result"].HasMember("run_id")) {
                        run_id = running["managed_result"]["run_id"].GetString();
                        if (capture_fixture.release_blocks >= blocks_before + 4) break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                ASSERT_TRUE(!run_id.empty());
                ASSERT_EQ(std::string(running["status"].GetString()), "running");
                ASSERT_EQ(std::string(running["managed_result"]["entities"][0]["history_relation"].GetString()),
                          "npm_basic_ipv4_history");
                auto prefix = query_history(run_id, "npm_running_prefix");
                for (int attempt = 0; prefix->num_rows() != 3 && attempt < 100; ++attempt) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    prefix = query_history(run_id, "npm_running_prefix");
                }
                ASSERT_EQ(prefix->num_rows(), 3);
                for (int64_t row = 0; row < prefix->num_rows(); ++row) {
                    ASSERT_EQ(prefix->GetColumnByName("is_final")->GetScalar(row).ValueOrDie()->ToString(), "false");
                    ASSERT_EQ(prefix->GetColumnByName("__npm_run_status")->GetScalar(row).ValueOrDie()->ToString(),
                              "writing");
                }
                const std::string stop_body =
                    "{\"runtime_task_id\":\"" + task_id + "\",\"mode\":\"" + (cancel ? "cancel" : "stop") + "\"}";
                if (durable) {
                    const auto control = cancel ? cancel_job : stop_job;
                    ASSERT_EQ(control("", "{\"job_id\":\"" + job_id + "\",\"task_id\":\"" + task_id + "\"}", rsp),
                              error::OK);
                } else {
                    ASSERT_EQ(stop_batch("/scheduler/batch/stop", stop_body, rsp), error::OK);
                }
                for (int attempt = 0; attempt < 500; ++attempt) {
                    ASSERT_EQ(status_batch("/scheduler/batch/status", identity_body, rsp), error::OK);
                    running.Parse(rsp.c_str());
                    const std::string status = running["status"].GetString();
                    if (status != "running" && status != "stopping") break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                ASSERT_EQ(std::string(running["status"].GetString()), cancel ? "cancelled" : "stopped");
                if (durable) {
                    const auto runs_job = FindRouteHandler(loader, "POST", "/tasks/jobs/runs");
                    ASSERT_EQ(runs_job("", "{\"job_id\":\"" + job_id + "\"}", rsp), error::OK);
                    dataset::Json history;
                    history.Parse(rsp.c_str());
                    ASSERT_EQ(dataset::Get(history["items"][0]["evidence"], "run_id"), run_id);
                    TaskRecord persisted;
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                    do {
                        ASSERT_EQ(task_store->GetTask(task_id, &persisted), 0);
                        if (persisted.status == (cancel ? TaskStatus::kCancelled : TaskStatus::kStopped)) break;
                        ASSERT_TRUE(std::chrono::steady_clock::now() < deadline);
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    } while (true);
                }
                auto history = query_history(run_id, "npm_stopped_history");
                ASSERT_EQ(history->num_rows(), cancel ? 3 : 4);
                for (int64_t row = 0; row < history->num_rows(); ++row) {
                    ASSERT_EQ(history->GetColumnByName("__npm_run_status")->GetScalar(row).ValueOrDie()->ToString(),
                              cancel ? "incomplete" : "completed");
                    const auto final = history->GetColumnByName("is_final")->GetScalar(row).ValueOrDie()->ToString();
                    ASSERT_EQ(final, !cancel && row == 3 ? "true" : "false");
                }
                ASSERT_EQ(capture_fixture.release_calls, readers_before + 1);
                ASSERT_EQ(capture_fixture.release_blocks.load(), blocks_before + 4);
            }
        capture_fixture.endless = false;
        capture_fixture.timeline = {1'000'000'001, 1'030'000'001};
        capture_fixture.batch_size = 2;
        capture_fixture.control_tail = true;
        const auto stop_sql = live_base + ",features='basic,icmp' INTO sqlite.local";
        const auto eof_run = run_managed(stop_sql);
        const auto eof_history = query_history(eof_run, "npm_stop_eof_reference");
        ASSERT_EQ(eof_history->num_rows(), 4);
        const auto eof_rows = normalized(eof_history);
        for (const bool cancel : {false, true}) {
            capture_fixture.hold_last_release = true;
            const int readers_before = capture_fixture.release_calls;
            const int blocks_before = capture_fixture.release_blocks;
            const int ready_before = capture_fixture.ready_readers;
            const std::string task_id = cancel ? "npm-fact-before-release-cancel" : "npm-fact-before-release-stop";
            rapidjson::Document request;
            request.SetObject();
            request.AddMember("runtime_task_id", rapidjson::Value(task_id.c_str(), request.GetAllocator()),
                              request.GetAllocator());
            request.AddMember("sql_text", rapidjson::Value(stop_sql.c_str(), request.GetAllocator()),
                              request.GetAllocator());
            rapidjson::StringBuffer body;
            rapidjson::Writer<rapidjson::StringBuffer> writer(body);
            request.Accept(writer);
            ASSERT_EQ(submit_batch("/scheduler/batch/submit", body.GetString(), rsp), error::OK);
            const std::string identity_body = "{\"runtime_task_id\":\"" + task_id + "\"}";
            // Open publishes all managed semantics before polling. Synchronize startup separately from Stop/Cancel.
            const auto startup_begin = std::chrono::steady_clock::now();
            while (capture_fixture.ready_readers == ready_before) {
                ASSERT_EQ(status_batch("/scheduler/batch/status", identity_body, rsp), error::OK);
                rapidjson::Document startup;
                startup.Parse(rsp.c_str());
                ASSERT_TRUE(!startup.HasParseError());
                const std::string startup_status = startup["status"].GetString();
                ASSERT_TRUE(startup_status == "pending" || startup_status == "running");
                ASSERT_TRUE(std::chrono::steady_clock::now() - startup_begin < std::chrono::seconds(30));
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            std::printf("[INFO] held-release startup ready after %lld ms\n",
                        static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   std::chrono::steady_clock::now() - startup_begin)
                                                   .count()));
            std::string run_id;
            rapidjson::Document status;
            for (int attempt = 0; attempt < 300; ++attempt) {
                ASSERT_EQ(status_batch("/scheduler/batch/status", identity_body, rsp), error::OK);
                status.Parse(rsp.c_str());
                ASSERT_TRUE(!status.HasParseError());
                ASSERT_TRUE(std::string(status["status"].GetString()) != "failed");
                if (status.HasMember("managed_result") && status["managed_result"].HasMember("run_id")) {
                    run_id = status["managed_result"]["run_id"].GetString();
                    if (capture_fixture.release_blocks == blocks_before + 1) break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            ASSERT_TRUE(!run_id.empty());
            ASSERT_EQ(capture_fixture.release_blocks.load(), blocks_before + 1);
            const auto history_sql = "SELECT * FROM npm_basic_ipv4_history WHERE __npm_run_id='" + run_id + "'";
            const auto prefix = query_history(run_id, "npm_fact_before_release_history");
            ASSERT_EQ(prefix->num_rows(), 3);
            for (int64_t row = 0; row < prefix->num_rows(); ++row) {
                ASSERT_EQ(prefix->GetColumnByName("period_complete")->GetScalar(row).ValueOrDie()->ToString(), "true");
                ASSERT_EQ(prefix->GetColumnByName("is_final")->GetScalar(row).ValueOrDie()->ToString(), "false");
                ASSERT_EQ(prefix->GetColumnByName("__npm_run_status")->GetScalar(row).ValueOrDie()->ToString(),
                          "writing");
            }
            const std::string stop_body =
                "{\"runtime_task_id\":\"" + task_id + "\",\"mode\":\"" + (cancel ? "cancel" : "stop") + "\"}";
            ASSERT_EQ(stop_batch("/scheduler/batch/stop", stop_body, rsp), error::OK);
            for (int attempt = 0; attempt < 300; ++attempt) {
                ASSERT_EQ(status_batch("/scheduler/batch/status", identity_body, rsp), error::OK);
                status.Parse(rsp.c_str());
                const std::string state = status["status"].GetString();
                if (state != "running" && state != "stopping") break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            ASSERT_EQ(std::string(status["status"].GetString()), cancel ? "cancelled" : "stopped");
            ASSERT_EQ(QueryCount(db, history_sql), cancel ? 3 : 4);
            if (cancel) {
                const auto history = query_history(run_id, "npm_cancelled_fact_history");
                ASSERT_TRUE(normalized(history) == normalized(prefix));
                for (int64_t row = 0; row < history->num_rows(); ++row)
                    ASSERT_EQ(history->GetColumnByName("__npm_run_status")->GetScalar(row).ValueOrDie()->ToString(),
                              "incomplete");
            }
            if (!cancel) {
                const auto history = query_history(run_id, "npm_pending_fact_history");
                ASSERT_TRUE(normalized(history) == eof_rows);
                for (int64_t row = 0; row < history->num_rows(); ++row)
                    ASSERT_EQ(history->GetColumnByName("__npm_run_status")->GetScalar(row).ValueOrDie()->ToString(),
                              "completed");
            }
            ASSERT_EQ(capture_fixture.release_calls, readers_before + 1);
            ASSERT_EQ(capture_fixture.release_blocks.load(), blocks_before + 1);
        }
        capture_fixture.hold_last_release = false;
        capture_fixture.control_tail = false;
        capture_fixture.batch_size = 1;
        capture_fixture.timeline.clear();

        const auto session_run = run_managed(
            "SELECT * FROM capturetest.live USING npm.basic WITH "
            "source_domains='7:77',features='basic,session',observing='session_ipv4' INTO sqlite.local");
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.npm_session_ipv4_final WHERE __npm_run_id='" + session_run +
                               "' INTO dataframe.npm_live_session"),
                       rsp),
                  error::OK);
        ASSERT_EQ(read_frame("npm_live_session")->num_rows(), 1);
        for (const auto mode :
             {SchedulerCaptureFixture::Mode::kSourceError, SchedulerCaptureFixture::Mode::kCancelled,
              SchedulerCaptureFixture::Mode::kReleaseError, SchedulerCaptureFixture::Mode::kInvalidPacket}) {
            capture_fixture.mode = mode;
            const int readers_before = capture_fixture.release_calls;
            const int rc = exec("/scheduler/batch/execute", MakeReq(live_base + " INTO sqlite.local"), rsp);
            if (mode == SchedulerCaptureFixture::Mode::kCancelled) {
                ASSERT_EQ(rc, error::OK);
                ASSERT_TRUE(rsp.find("\"status\":\"cancelled\"") != std::string::npos);
            } else
                ASSERT_TRUE(rc != error::OK);
            ASSERT_EQ(capture_fixture.release_calls, readers_before + 1);
        }
        capture_fixture.mode = SchedulerCaptureFixture::Mode::kNormal;

        const std::string managed_sql = "SELECT * FROM " + input_namespace +
                                        " USING npm.basic WITH features='basic,session',observing='session_ipv4' INTO "
                                        "sqlite.local";
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(managed_sql), rsp), error::OK);
        rapidjson::Document managed_completed;
        managed_completed.Parse(rsp.c_str());
        ASSERT_TRUE(!managed_completed.HasParseError() && managed_completed.IsObject());
        ASSERT_EQ(std::string(managed_completed["status"].GetString()), "completed");
        ASSERT_TRUE(managed_completed.HasMember("result") && managed_completed["result"].IsObject());
        const auto& managed_result = managed_completed["result"];
        ASSERT_TRUE(managed_result.HasMember("run_id") && managed_result["run_id"].IsString());
        ASSERT_EQ(std::string(managed_result["run_status"].GetString()), "completed");
        ASSERT_EQ(std::string(managed_result["metadata_status"].GetString()), "known");
        ASSERT_TRUE(managed_result["rows_written"].IsInt64() && managed_result["rows_written"].GetInt64() >= 2);
        ASSERT_TRUE(managed_result["entities"].IsArray() && managed_result["entities"].Size() == 4);
        const std::string managed_run_id = managed_result["run_id"].GetString();
        std::string basic_latest_relation;
        for (const auto& entity : managed_result["entities"].GetArray()) {
            ASSERT_TRUE(entity.IsObject());
            ASSERT_TRUE(entity.HasMember("entity_id") && entity["entity_id"].IsString());
            ASSERT_TRUE(entity.HasMember("schema_version") && entity["schema_version"].IsUint());
            ASSERT_TRUE(entity.HasMember("history_relation") && entity["history_relation"].IsString());
            ASSERT_TRUE(entity.HasMember("latest_relation") && entity["latest_relation"].IsString());
            ASSERT_TRUE(entity.HasMember("final_relation") && entity["final_relation"].IsString());
            ASSERT_TRUE(entity.HasMember("rows_written") && entity["rows_written"].IsInt64());
            const std::string entity_id = entity["entity_id"].GetString();
            ASSERT_EQ(std::string(entity["history_relation"].GetString()), "npm_" + entity_id + "_history");
            ASSERT_EQ(std::string(entity["latest_relation"].GetString()), "npm_" + entity_id + "_latest");
            ASSERT_EQ(std::string(entity["final_relation"].GetString()), "npm_" + entity_id + "_final");
            if (entity_id == "basic_ipv4") basic_latest_relation = entity["latest_relation"].GetString();
        }
        ASSERT_TRUE(!managed_run_id.empty() && !basic_latest_relation.empty());
        const auto filtered_family =
            run_managed("SELECT session_id FROM " + input_namespace +
                        " USING npm.basic WITH features='basic,session',observing='session_ipv4' WHERE session_id < 0 "
                        "INTO sqlite.local");
        for (const auto& entity : managed_result["entities"].GetArray()) {
            const std::string table = entity["history_relation"].GetString();
            const auto count = entity["rows_written"].GetInt64();
            const auto history = [&](const std::string& id) {
                return "SELECT * FROM " + table + " WHERE __npm_run_id='" + id + "'";
            };
            ASSERT_EQ(QueryCount(db, history(filtered_family)), count);
            if (!count) continue;
            const auto read = [&](const std::string& id, const std::string& name) {
                ASSERT_EQ(exec("",
                               MakeReq("SELECT * FROM sqlite.local." + table + " WHERE __npm_run_id='" + id +
                                       "' INTO dataframe." + name),
                               rsp),
                          error::OK);
                return read_frame(name);
            };
            const auto before = read(managed_run_id, "before_filter"), after = read(filtered_family, "after_filter");
            ASSERT_TRUE(before->schema()->Equals(*after->schema()));
            for (int i = 0; i < before->num_columns(); ++i) {
                const auto& field = before->schema()->field(i)->name();
                if (field.rfind("__npm_", 0) && field != "observed_at")
                    ASSERT_TRUE(before->column(i)->Equals(*after->column(i)));
            }
        }
        const std::string managed_query_dataframe = "scheduler_npm_managed_latest";
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local." + basic_latest_relation + " WHERE __npm_run_id='" +
                               managed_run_id + "' INTO dataframe." + managed_query_dataframe),
                       rsp),
                  error::OK);
        auto managed_query_output =
            std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(managed_query_dataframe.c_str()));
        ASSERT_TRUE(managed_query_output != nullptr);
        DataFrame managed_query_result;
        ASSERT_EQ(managed_query_output->Read(&managed_query_result), 0);
        const auto managed_query_batch = managed_query_result.ToArrow();
        ASSERT_TRUE(managed_query_batch != nullptr && managed_query_batch->num_rows() == 1);
        const auto queried_run_ids =
            std::dynamic_pointer_cast<arrow::StringArray>(managed_query_batch->GetColumnByName("__npm_run_id"));
        const auto queried_run_status =
            std::dynamic_pointer_cast<arrow::StringArray>(managed_query_batch->GetColumnByName("__npm_run_status"));
        ASSERT_TRUE(queried_run_ids && queried_run_status);
        ASSERT_EQ(queried_run_ids->GetString(0), managed_run_id);
        ASSERT_EQ(queried_run_status->GetString(0), "completed");
        const auto queried_domains = std::dynamic_pointer_cast<arrow::UInt64Array>(
            managed_query_batch->GetColumnByName("observation_domain_id"));
        ASSERT_TRUE(queried_domains != nullptr);
        ASSERT_EQ(queried_domains->Value(0), 0U);
        ASSERT_EQ(registry->Unregister(managed_query_dataframe.c_str()), 0);

        ASSERT_EQ(db->ExecuteSql("CREATE TRIGGER npm_live_consumer_fail BEFORE INSERT ON npm_basic_ipv4_data "
                                 "BEGIN SELECT RAISE(FAIL, 'fixture consumer failure'); END"),
                  0);
        const int consumer_releases_before = capture_fixture.release_calls;
        const std::string consumer_fail_sql =
            R"JSON(SELECT * FROM capturetest.live USING npm.basic WITH input_namespace='capturetest.live',source_domains='7:77',parameters='{"schema_version":1,"core":{"run_mode":"realtime"}}' INTO sqlite.local)JSON";
        const int consumer_fail_rc = exec("/scheduler/batch/execute", MakeReq(consumer_fail_sql), rsp);
        ASSERT_TRUE(consumer_fail_rc != error::OK);
        ASSERT_EQ(capture_fixture.release_calls, consumer_releases_before + 1);
        ASSERT_EQ(db->ExecuteSql("DROP TRIGGER npm_live_consumer_fail"), 0);

        const auto dns_entity = npm::NpmDnsTransactionEntityDescriptor(flowsql::packet::AddressFamily::kIPv4);
        auto dns_factory = npm::MakeNpmDatabaseResultConsumerFactory(db, input_namespace);
        auto dns_budget = std::make_shared<SchedulerDnsBudget>();
        const std::string dns_run_id = "scheduler-dns-" + suffix;
        std::unique_ptr<npm::INpmManagedResultConsumer> dns_consumer;
        ASSERT_EQ(dns_factory->Create({"scheduler-dns-task", dns_run_id}, {dns_entity}, dns_budget, &dns_consumer), 0);
        ASSERT_TRUE(dns_consumer != nullptr);
        ASSERT_EQ(
            dns_consumer->Consume({"scheduler-dns-task", dns_run_id}, dns_entity, *MakeSchedulerDnsRows(dns_entity)),
            0);
        ASSERT_EQ(dns_consumer->Finish(), 0);
        ASSERT_EQ(dns_budget->Usage().pending_output_bytes, 0ULL);
        for (const char* relation : {"history", "latest", "final"}) {
            const std::string dataframe_name = std::string("scheduler_dns_") + relation;
            const std::string sql = "SELECT * FROM sqlite.local.npm_dns_transaction_ipv4_" + std::string(relation) +
                                    " WHERE __npm_run_id='" + dns_run_id + "' INTO dataframe." + dataframe_name;
            ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(sql), rsp), error::OK);
            auto result_channel = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(dataframe_name.c_str()));
            ASSERT_TRUE(result_channel != nullptr);
            DataFrame result;
            ASSERT_EQ(result_channel->Read(&result), 0);
            auto batch = result.ToArrow();
            ASSERT_TRUE(batch != nullptr && batch->num_rows() == 1);
            const auto run_ids = std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("__npm_run_id"));
            ASSERT_TRUE(run_ids && run_ids->GetString(0) == dns_run_id);
            ASSERT_TRUE(batch->GetColumnByName("outcome") != nullptr);
            ASSERT_EQ(registry->Unregister(dataframe_name.c_str()), 0);
        }
        ASSERT_EQ(
            QueryCount(db, "SELECT * FROM npm_dns_transaction_ipv4_final WHERE __npm_run_id='" + managed_run_id + "'"),
            0);

        const std::string http1_channel = "scheduler_npm_http1";
        ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(http1_channel, pcap_npm_http1), rsp),
                  error::OK);
        const std::string http1_source = "pcapfile." + http1_channel;
        const std::string http1_with =
            " WITH input_namespace='" + http1_source +
            "',source_domains='0:77',features='http1,labeling',observing='http1_transaction_ipv4',parameters='" +
            R"({"schema_version":1,"core":{"labeling":"config.http1-e2e@1"},"http1":{"primary_label_ids":[1001]}})" +
            "'";
        const std::string http1_dataframe_name = "scheduler_npm_http1_front";
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM " + http1_source + " USING npm.basic" + http1_with + " INTO dataframe." +
                               http1_dataframe_name),
                       rsp),
                  error::OK);
        auto http1_output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(http1_dataframe_name.c_str()));
        ASSERT_TRUE(http1_output != nullptr);
        DataFrame http1_result;
        ASSERT_EQ(http1_output->Read(&http1_result), 0);
        const auto http1_batch = http1_result.ToArrow();
        const auto http1_entity = npm::NpmHttp1TransactionEntityDescriptor(flowsql::packet::AddressFamily::kIPv4);
        ASSERT_TRUE(http1_batch != nullptr && http1_batch->num_rows() == 1);
        ASSERT_TRUE(http1_batch->schema()->Equals(*http1_entity.schema, true));
        const auto http1_outcome =
            std::dynamic_pointer_cast<arrow::StringArray>(http1_batch->GetColumnByName("outcome"));
        const auto http1_status =
            std::dynamic_pointer_cast<arrow::UInt16Array>(http1_batch->GetColumnByName("status_code"));
        const auto http1_latency =
            std::dynamic_pointer_cast<arrow::Int64Array>(http1_batch->GetColumnByName("latency_ns"));
        const auto http1_domain =
            std::dynamic_pointer_cast<arrow::UInt64Array>(http1_batch->GetColumnByName("observation_domain_id"));
        ASSERT_TRUE(http1_outcome && http1_status && http1_latency && http1_domain);
        ASSERT_EQ(http1_outcome->GetString(0), "matched");
        ASSERT_EQ(http1_status->Value(0), 200);
        ASSERT_EQ(http1_latency->Value(0), 100000);
        ASSERT_EQ(http1_domain->Value(0), 77ULL);
        ASSERT_EQ(registry->Unregister(http1_dataframe_name.c_str()), 0);

        std::vector<std::string> http1_run_ids;
        for (int run = 0; run < 2; ++run) {
            ASSERT_EQ(
                exec("/scheduler/batch/execute",
                     MakeReq("SELECT * FROM " + http1_source + " USING npm.basic" + http1_with + " INTO sqlite.local"),
                     rsp),
                error::OK);
            rapidjson::Document completed;
            completed.Parse(rsp.c_str());
            ASSERT_TRUE(!completed.HasParseError() && completed.IsObject());
            ASSERT_EQ(std::string(completed["status"].GetString()), "completed");
            const auto& result = completed["result"];
            ASSERT_EQ(std::string(result["run_status"].GetString()), "completed");
            ASSERT_EQ(result["rows_written"].GetInt64(), 1);
            ASSERT_TRUE(result["entities"].IsArray() && result["entities"].Size() == 2);
            const auto& entity = result["entities"][0];
            ASSERT_EQ(std::string(entity["entity_id"].GetString()), "http1_transaction_ipv4");
            ASSERT_EQ(entity["schema_version"].GetUint(), 1U);
            http1_run_ids.emplace_back(result["run_id"].GetString());
            ASSERT_TRUE(!http1_run_ids.back().empty());
        }
        ASSERT_TRUE(http1_run_ids[0] != http1_run_ids[1]);
        for (const char* relation : {"history", "latest", "final"}) {
            const std::string name = "npm_http1_transaction_ipv4_" + std::string(relation);
            for (size_t run = 0; run < http1_run_ids.size(); ++run) {
                const std::string destination = "scheduler_http1_" + std::string(relation) + std::to_string(run);
                ASSERT_EQ(exec("/scheduler/batch/execute",
                               MakeReq("SELECT * FROM sqlite.local." + name + " WHERE __npm_run_id='" +
                                       http1_run_ids[run] + "' INTO dataframe." + destination),
                               rsp),
                          error::OK);
                auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(destination.c_str()));
                ASSERT_TRUE(output != nullptr);
                DataFrame frame;
                ASSERT_EQ(output->Read(&frame), 0);
                auto batch = frame.ToArrow();
                ASSERT_TRUE(batch != nullptr && batch->num_rows() == 1);
                for (const auto& field : http1_entity.schema->fields()) {
                    ASSERT_TRUE(batch->GetColumnByName(field->name()) != nullptr);
                }
                const auto ids = std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("__npm_run_id"));
                const auto statuses =
                    std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("__npm_run_status"));
                const auto outcomes = std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("outcome"));
                ASSERT_TRUE(ids && statuses && outcomes);
                ASSERT_EQ(ids->GetString(0), http1_run_ids[run]);
                ASSERT_EQ(statuses->GetString(0), "completed");
                ASSERT_EQ(outcomes->GetString(0), "matched");
                ASSERT_EQ(registry->Unregister(destination.c_str()), 0);
                ASSERT_EQ(QueryCount(db, "SELECT * FROM " + name + " WHERE __npm_run_id='" + http1_run_ids[run] + "'"),
                          1);
            }
            ASSERT_EQ(QueryCount(db, "SELECT * FROM " + name + " WHERE __npm_run_id='" + managed_run_id + "'"), 0);
        }
        ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(http1_channel), rsp), error::OK);

        const std::string tls_channel = "scheduler_npm_tls";
        ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(tls_channel, pcap_npm_tls), rsp),
                  error::OK);
        const std::string tls_source = "pcapfile." + tls_channel;
        const std::string tls_with =
            " WITH input_namespace='" + tls_source +
            "',source_domains='0:77',features='tls,labeling',observing='tls_handshake_ipv4',parameters='" +
            R"({"schema_version":1,"core":{"labeling":"config.http1-e2e@1"},"tls":{"primary_label_ids":[1001]}})" + "'";
        const std::string tls_dataframe_name = "scheduler_npm_tls_front";
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM " + tls_source + " USING npm.basic" + tls_with + " INTO dataframe." +
                               tls_dataframe_name),
                       rsp),
                  error::OK);
        auto tls_output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(tls_dataframe_name.c_str()));
        ASSERT_TRUE(tls_output != nullptr);
        DataFrame tls_result;
        ASSERT_EQ(tls_output->Read(&tls_result), 0);
        const auto tls_batch = tls_result.ToArrow();
        const auto tls_entity = npm::NpmTlsHandshakeEntityDescriptor(flowsql::packet::AddressFamily::kIPv4);
        ASSERT_TRUE(tls_batch != nullptr && tls_batch->num_rows() == 1);
        ASSERT_TRUE(tls_batch->schema()->Equals(*tls_entity.schema, true));
        const auto tls_outcome = std::dynamic_pointer_cast<arrow::StringArray>(tls_batch->GetColumnByName("outcome"));
        const auto tls_reason =
            std::dynamic_pointer_cast<arrow::StringArray>(tls_batch->GetColumnByName("incomplete_reason"));
        const auto tls_version =
            std::dynamic_pointer_cast<arrow::UInt16Array>(tls_batch->GetColumnByName("selected_version"));
        const auto tls_latency =
            std::dynamic_pointer_cast<arrow::Int64Array>(tls_batch->GetColumnByName("server_hello_latency_ns"));
        const auto tls_domain =
            std::dynamic_pointer_cast<arrow::UInt64Array>(tls_batch->GetColumnByName("observation_domain_id"));
        ASSERT_TRUE(tls_outcome && tls_reason && tls_version && tls_latency && tls_domain);
        ASSERT_EQ(tls_outcome->GetString(0), "server_hello_observed");
        ASSERT_EQ(tls_reason->GetString(0), "encrypted_after_server_hello");
        ASSERT_EQ(tls_version->Value(0), 0x0304);
        ASSERT_EQ(tls_latency->Value(0), 100000);
        ASSERT_EQ(tls_domain->Value(0), 77ULL);
        ASSERT_EQ(registry->Unregister(tls_dataframe_name.c_str()), 0);

        std::vector<std::string> tls_run_ids;
        for (int run = 0; run < 2; ++run) {
            ASSERT_EQ(
                exec("/scheduler/batch/execute",
                     MakeReq("SELECT * FROM " + tls_source + " USING npm.basic" + tls_with + " INTO sqlite.local"),
                     rsp),
                error::OK);
            rapidjson::Document completed;
            completed.Parse(rsp.c_str());
            ASSERT_TRUE(!completed.HasParseError() && completed.IsObject());
            ASSERT_EQ(std::string(completed["status"].GetString()), "completed");
            const auto& result = completed["result"];
            ASSERT_EQ(std::string(result["run_status"].GetString()), "completed");
            ASSERT_EQ(result["rows_written"].GetInt64(), 1);
            ASSERT_TRUE(result["entities"].IsArray() && result["entities"].Size() == 2);
            ASSERT_EQ(std::string(result["entities"][0]["entity_id"].GetString()), "tls_handshake_ipv4");
            ASSERT_EQ(result["entities"][0]["schema_version"].GetUint(), 1U);
            tls_run_ids.emplace_back(result["run_id"].GetString());
            ASSERT_TRUE(!tls_run_ids.back().empty());
        }
        ASSERT_TRUE(tls_run_ids[0] != tls_run_ids[1]);
        for (const char* relation : {"history", "latest", "final"}) {
            const std::string name = "npm_tls_handshake_ipv4_" + std::string(relation);
            for (size_t run = 0; run < tls_run_ids.size(); ++run) {
                const std::string destination = "scheduler_tls_" + std::string(relation) + std::to_string(run);
                ASSERT_EQ(exec("/scheduler/batch/execute",
                               MakeReq("SELECT * FROM sqlite.local." + name + " WHERE __npm_run_id='" +
                                       tls_run_ids[run] + "' INTO dataframe." + destination),
                               rsp),
                          error::OK);
                auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(destination.c_str()));
                ASSERT_TRUE(output != nullptr);
                DataFrame frame;
                ASSERT_EQ(output->Read(&frame), 0);
                auto batch = frame.ToArrow();
                ASSERT_TRUE(batch != nullptr && batch->num_rows() == 1);
                for (const auto& field : tls_entity.schema->fields()) {
                    ASSERT_TRUE(batch->GetColumnByName(field->name()) != nullptr);
                }
                const auto ids = std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("__npm_run_id"));
                const auto statuses =
                    std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("__npm_run_status"));
                const auto outcomes = std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("outcome"));
                ASSERT_TRUE(ids && statuses && outcomes);
                ASSERT_EQ(ids->GetString(0), tls_run_ids[run]);
                ASSERT_EQ(statuses->GetString(0), "completed");
                ASSERT_EQ(outcomes->GetString(0), "server_hello_observed");
                ASSERT_EQ(registry->Unregister(destination.c_str()), 0);
                ASSERT_EQ(QueryCount(db, "SELECT * FROM " + name + " WHERE __npm_run_id='" + tls_run_ids[run] + "'"),
                          1);
            }
            ASSERT_EQ(QueryCount(db, "SELECT * FROM " + name + " WHERE __npm_run_id='" + managed_run_id + "'"), 0);
        }
        ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(tls_channel), rsp), error::OK);

        const std::string icmp_channel = "scheduler_npm_icmp";
        ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(icmp_channel, pcap_npm_icmp), rsp),
                  error::OK);
        const std::string icmp_source = "pcapfile." + icmp_channel;
        const std::string icmp_with =
            " WITH input_namespace='" + icmp_source +
            "',source_domains='0:77',features='icmp',observing='icmp_event_ipv4',parameters='" +
            R"({"schema_version":1,"icmp":{"echo_timeout_ns":5000000000}})" + "'";
        const std::string icmp_dataframe_name = "scheduler_npm_icmp_front";
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM " + icmp_source + " USING npm.basic" + icmp_with + " INTO dataframe." +
                               icmp_dataframe_name),
                       rsp),
                  error::OK);
        auto icmp_output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(icmp_dataframe_name.c_str()));
        ASSERT_TRUE(icmp_output != nullptr);
        DataFrame icmp_result;
        ASSERT_EQ(icmp_output->Read(&icmp_result), 0);
        const auto icmp_batch = icmp_result.ToArrow();
        const auto icmp_entity = npm::NpmIcmpEventEntityDescriptor(flowsql::packet::AddressFamily::kIPv4);
        ASSERT_TRUE(icmp_batch != nullptr && icmp_batch->num_rows() == 1);
        ASSERT_TRUE(icmp_batch->schema()->Equals(*icmp_entity.schema, true));
        const auto icmp_outcome = std::dynamic_pointer_cast<arrow::StringArray>(icmp_batch->GetColumnByName("outcome"));
        const auto icmp_latency =
            std::dynamic_pointer_cast<arrow::Int64Array>(icmp_batch->GetColumnByName("latency_ns"));
        const auto icmp_domain =
            std::dynamic_pointer_cast<arrow::UInt64Array>(icmp_batch->GetColumnByName("observation_domain_id"));
        ASSERT_TRUE(icmp_outcome && icmp_latency && icmp_domain);
        ASSERT_EQ(icmp_outcome->GetString(0), "echo_matched");
        ASSERT_EQ(icmp_latency->Value(0), 100000);
        ASSERT_EQ(icmp_domain->Value(0), 77ULL);
        ASSERT_EQ(registry->Unregister(icmp_dataframe_name.c_str()), 0);

        std::vector<std::string> icmp_run_ids;
        for (int run = 0; run < 2; ++run) {
            ASSERT_EQ(
                exec("/scheduler/batch/execute",
                     MakeReq("SELECT * FROM " + icmp_source + " USING npm.basic" + icmp_with + " INTO sqlite.local"),
                     rsp),
                error::OK);
            rapidjson::Document completed;
            completed.Parse(rsp.c_str());
            ASSERT_TRUE(!completed.HasParseError() && completed.IsObject());
            ASSERT_EQ(std::string(completed["status"].GetString()), "completed");
            const auto& result = completed["result"];
            ASSERT_EQ(std::string(result["run_status"].GetString()), "completed");
            ASSERT_EQ(result["rows_written"].GetInt64(), 1);
            ASSERT_TRUE(result["entities"].IsArray() && result["entities"].Size() == 2);
            ASSERT_EQ(std::string(result["entities"][0]["entity_id"].GetString()), "icmp_event_ipv4");
            ASSERT_EQ(result["entities"][0]["schema_version"].GetUint(), 1U);
            icmp_run_ids.emplace_back(result["run_id"].GetString());
        }
        ASSERT_TRUE(icmp_run_ids[0] != icmp_run_ids[1]);
        for (const char* relation : {"history", "latest", "final"}) {
            const std::string name = "npm_icmp_event_ipv4_" + std::string(relation);
            for (size_t run = 0; run < icmp_run_ids.size(); ++run) {
                const std::string destination = "scheduler_icmp_" + std::string(relation) + std::to_string(run);
                ASSERT_EQ(exec("/scheduler/batch/execute",
                               MakeReq("SELECT * FROM sqlite.local." + name + " WHERE __npm_run_id='" +
                                       icmp_run_ids[run] + "' INTO dataframe." + destination),
                               rsp),
                          error::OK);
                auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(destination.c_str()));
                ASSERT_TRUE(output != nullptr);
                DataFrame frame;
                ASSERT_EQ(output->Read(&frame), 0);
                auto batch = frame.ToArrow();
                ASSERT_TRUE(batch != nullptr && batch->num_rows() == 1);
                for (const auto& field : icmp_entity.schema->fields())
                    ASSERT_TRUE(batch->GetColumnByName(field->name()) != nullptr);
                const auto ids = std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("__npm_run_id"));
                const auto outcomes = std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("outcome"));
                ASSERT_TRUE(ids && outcomes);
                ASSERT_EQ(ids->GetString(0), icmp_run_ids[run]);
                ASSERT_EQ(outcomes->GetString(0), "echo_matched");
                ASSERT_EQ(registry->Unregister(destination.c_str()), 0);
                ASSERT_EQ(QueryCount(db, "SELECT * FROM " + name + " WHERE __npm_run_id='" + icmp_run_ids[run] + "'"),
                          1);
            }
        }
        ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(icmp_channel), rsp), error::OK);

        const std::string metadata_dataframe = "scheduler_npm_run_source";
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT input_namespace FROM sqlite.local.npm_result_runs WHERE run_id='" +
                               managed_run_id + "' INTO dataframe." + metadata_dataframe),
                       rsp),
                  error::OK);
        auto metadata_output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(metadata_dataframe.c_str()));
        ASSERT_TRUE(metadata_output != nullptr);
        DataFrame metadata_result;
        ASSERT_EQ(metadata_output->Read(&metadata_result), 0);
        const auto metadata_batch = metadata_result.ToArrow();
        ASSERT_TRUE(metadata_batch != nullptr && metadata_batch->num_rows() == 1);
        const auto namespaces =
            std::dynamic_pointer_cast<arrow::StringArray>(metadata_batch->GetColumnByName("input_namespace"));
        ASSERT_TRUE(namespaces != nullptr);
        ASSERT_EQ(namespaces->GetString(0), input_namespace);
        ASSERT_EQ(registry->Unregister(metadata_dataframe.c_str()), 0);
        ASSERT_TRUE(!registry->Get("local"));
        ASSERT_EQ(
            exec("/scheduler/batch/execute",
                 MakeReq("SELECT session_id FROM " + input_namespace + " USING npm.basic INTO sqlite.local"), rsp),
            error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("SELECT *") != std::string::npos);
        const int filtered_rc =
            exec("/scheduler/batch/execute",
                 MakeReq("SELECT * FROM " + input_namespace +
                         " USING npm.basic WITH observing='basic_ipv4' WHERE session_id > 0 INTO sqlite.local"),
                 rsp);
        if (filtered_rc != error::OK) std::fprintf(stderr, "managed observing filter: %s\n", rsp.c_str());
        ASSERT_EQ(filtered_rc, error::OK);
        rapidjson::Document filtered_managed;
        filtered_managed.Parse(rsp.c_str());
        ASSERT_EQ(filtered_managed["result"]["entities"].Size(), 2U);
        const std::string filtered_run = filtered_managed["result"]["run_id"].GetString();
        ASSERT_EQ(QueryCount(db, "SELECT * FROM npm_basic_ipv4_history WHERE __npm_run_id='" + filtered_run + "'"), 1);
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT session_id FROM " + input_namespace +
                               " USING npm.basic WITH observing='basic_ipv4' WHERE session_id < 0 INTO sqlite.local"),
                       rsp),
                  error::OK);
        filtered_managed.Parse(rsp.c_str());
        const std::string projected_run = filtered_managed["result"]["run_id"].GetString();
        ASSERT_EQ(QueryCount(db, "SELECT * FROM npm_basic_ipv4_history WHERE __npm_run_id='" + projected_run + "'"), 1);
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM " + input_namespace +
                               " USING npm.basic WHERE session_id > 0 INTO sqlite.local"),
                       rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("operator-stage WHERE") != std::string::npos);
        ASSERT_EQ(
            exec("/scheduler/batch/execute",
                 MakeReq("SELECT * FROM " + input_namespace + " USING npm.basic INTO sqlite.local.user_table"), rsp),
            error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("two-part") != std::string::npos);
        ASSERT_EQ(
            exec("/scheduler/batch/execute",
                 MakeReq("SELECT * FROM " + input_namespace + " USING test.packet_to_protocol INTO sqlite.local"), rsp),
            error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("does not support managed sink") != std::string::npos);

        CppOperatorCapabilityLease live_lease;
        ASSERT_EQ(capability_registry->Acquire("npm", "basic", IID_BLOCK_TRANSFORM_OPERATOR, &live_lease), 0);
        auto* live_provider = static_cast<IBlockTransformOperator*>(live_lease.capability);
        ASSERT_TRUE(live_provider != nullptr);
        const std::string live_task_id = "npm-live-deactivation";
        const std::string live_with = "{\"input_namespace\":\"" + input_namespace + "\",\"source_domains\":\"0:77\"}";
        const std::string live_filter = R"({"version":1,"root":null})";
        BlockTransformTaskConfig live_config;
        live_config.task_id = live_task_id.c_str();
        live_config.with_params_json = live_with.c_str();
        live_config.pushed_filter_plan_json = live_filter.c_str();
        IBlockTransformTask* live_task = nullptr;
        ASSERT_EQ(live_provider->CreateTask(live_config, &live_task), 0);
        ASSERT_TRUE(live_task != nullptr);
        auto* managed_live_task = dynamic_cast<IBlockTransformManagedSinkTask*>(live_task);
        ASSERT_TRUE(managed_live_task != nullptr);
        BlockTransformManagedSinkBinding binding;
        binding.sink_channel = db;
        binding.target = "sqlite.local";
        binding.category = "sqlite";
        binding.name = "local";
        binding.relation = "";
        auto invalid_binding = binding;
        invalid_binding.contract_version += 1;
        ASSERT_EQ(managed_live_task->BindManagedSink(invalid_binding), EINVAL);
        invalid_binding = binding;
        invalid_binding.relation = "user_table";
        ASSERT_EQ(managed_live_task->BindManagedSink(invalid_binding), EINVAL);
        invalid_binding = binding;
        invalid_binding.target = "sqlite.other";
        ASSERT_EQ(managed_live_task->BindManagedSink(invalid_binding), EINVAL);
        ASSERT_EQ(managed_live_task->BindManagedSink(binding), 0);
        ASSERT_EQ(managed_live_task->BindManagedSink(binding), EALREADY);
        std::shared_ptr<arrow::Schema> managed_output_schema;
        ASSERT_EQ(live_task->Open(packet::PacketSchema(), &managed_output_schema), 0);
        ASSERT_TRUE(managed_output_schema != nullptr);
        rapidjson::Document writing_result;
        writing_result.Parse(managed_live_task->ManagedSinkResultJson().c_str());
        ASSERT_TRUE(!writing_result.HasParseError() && writing_result.IsObject());
        ASSERT_EQ(std::string(writing_result["run_status"].GetString()), "writing");
        ASSERT_EQ(std::string(writing_result["metadata_status"].GetString()), "known");
        ASSERT_EQ(writing_result["rows_written"].GetInt64(), 0);
        ASSERT_TRUE(writing_result["entities"].IsArray() && writing_result["entities"].Size() == 2);
        const auto* inspector = dynamic_cast<IIsolatedRunRecovery*>(live_provider);
        ASSERT_TRUE(inspector != nullptr);
        IsolatedRunRequest inspection{"old-task", input_namespace, live_with, dataset::Encode(writing_result), db};
        const auto writing_id = dataset::Get(writing_result, "run_id");
        ASSERT_TRUE(!writing_id.empty() && inspector->InspectRun(inspection).previous_run_id == writing_id);
        for (const auto& [key, value] :
             std::vector<std::pair<const char*, const char*>>{{"run_status", "completed"},
                                                              {"run_status", "incomplete"},
                                                              {"metadata_status", "unknown"},
                                                              {"run_id", "missing"},
                                                              {"operator_task_id", "unrelated"}}) {
            auto changed = inspection;
            dataset::Json evidence;
            evidence.Parse(changed.evidence_json.c_str());
            dataset::Set(evidence, key, std::string(value), evidence.GetAllocator());
            changed.evidence_json = dataset::Encode(evidence);
            const auto decision = inspector->InspectRun(changed);
            ASSERT_TRUE(decision.previous_run_id.empty() && !decision.reason.empty());
        }
        ASSERT_EQ(deactivate("/operators/deactivate", plugin_request, rsp), error::CONFLICT);
        ASSERT_TRUE(rsp.find("plugin is in use") != std::string::npos);
        live_task->Cancel();
        rapidjson::Document cancelled_result;
        cancelled_result.Parse(managed_live_task->ManagedSinkResultJson().c_str());
        ASSERT_TRUE(!cancelled_result.HasParseError() && cancelled_result.IsObject());
        ASSERT_EQ(std::string(cancelled_result["run_status"].GetString()), "incomplete");
        ASSERT_EQ(std::string(cancelled_result["metadata_status"].GetString()), "known");
        // Task may have persisted the writing snapshot before the database recorded the terminal status.
        ASSERT_TRUE(inspector->InspectRun(inspection).previous_run_id.empty());
        live_provider->ReleaseTask(live_task);
        live_lease = {};

        pcap_protocol.Reset();
        const std::string sql = make_npm_sql(dataframe_name);
        const int64_t result_started_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(sql), rsp), error::OK);
        const int64_t result_finished_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();

        rapidjson::Document completed;
        completed.Parse(rsp.c_str());
        ASSERT_TRUE(!completed.HasParseError() && completed.IsObject());
        ASSERT_TRUE(completed.HasMember("status") && completed["status"].IsString());
        ASSERT_EQ(std::string(completed["status"].GetString()), "completed");
        ASSERT_TRUE(completed.HasMember("rows") && completed["rows"].IsInt64());
        ASSERT_EQ(completed["rows"].GetInt64(), 1);
        ASSERT_TRUE(completed.HasMember("result_row_count") && completed["result_row_count"].IsInt64());
        ASSERT_EQ(completed["result_row_count"].GetInt64(), 1);
        ASSERT_TRUE(completed.HasMember("result_target") && completed["result_target"].IsString());
        ASSERT_EQ(std::string(completed["result_target"].GetString()), "dataframe." + dataframe_name);
        ASSERT_EQ(pcap_protocol.layer_calls, 1);

        auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(dataframe_name.c_str()));
        ASSERT_TRUE(output != nullptr);
        DataFrame result;
        ASSERT_EQ(output->Read(&result), 0);
        const auto batch = result.ToArrow();
        ASSERT_TRUE(batch != nullptr);
        ASSERT_EQ(batch->num_rows(), 1);
        AssertSchedulerE2eNpmBasicSchema(batch->schema());

        const auto session_id = std::dynamic_pointer_cast<arrow::UInt64Array>(batch->GetColumnByName("session_id"));
        const auto domain =
            std::dynamic_pointer_cast<arrow::UInt64Array>(batch->GetColumnByName("observation_domain_id"));
        const auto revision = std::dynamic_pointer_cast<arrow::UInt64Array>(batch->GetColumnByName("revision"));
        const auto observed_at = std::dynamic_pointer_cast<arrow::Int64Array>(batch->GetColumnByName("observed_at"));
        const auto is_final = std::dynamic_pointer_cast<arrow::BooleanArray>(batch->GetColumnByName("is_final"));
        ASSERT_TRUE(batch->GetColumnByName("ip_family") == nullptr);
        const auto transport =
            std::dynamic_pointer_cast<arrow::UInt8Array>(batch->GetColumnByName("transport_protocol"));
        ASSERT_TRUE(session_id && domain && revision && observed_at && is_final && transport);
        ASSERT_EQ(session_id->Value(0), 1);
        ASSERT_EQ(domain->Value(0), 77);
        ASSERT_EQ(revision->Value(0), 1);
        ASSERT_TRUE(observed_at->Value(0) >= result_started_ns && observed_at->Value(0) <= result_finished_ns);
        ASSERT_TRUE(is_final->Value(0));
        ASSERT_EQ(transport->Value(0), 6);

        const auto a_ip = std::dynamic_pointer_cast<arrow::UInt32Array>(batch->GetColumnByName("a_ip"));
        const auto b_ip = std::dynamic_pointer_cast<arrow::UInt32Array>(batch->GetColumnByName("b_ip"));
        const auto a_port = std::dynamic_pointer_cast<arrow::UInt16Array>(batch->GetColumnByName("a_port"));
        const auto b_port = std::dynamic_pointer_cast<arrow::UInt16Array>(batch->GetColumnByName("b_port"));
        const auto first_ns = std::dynamic_pointer_cast<arrow::Int64Array>(batch->GetColumnByName("first_ns"));
        const auto last_ns = std::dynamic_pointer_cast<arrow::Int64Array>(batch->GetColumnByName("last_ns"));
        ASSERT_TRUE(a_ip && b_ip && a_port && b_port && first_ns && last_ns);
        ASSERT_EQ(a_ip->Value(0), 0xc0000201U);
        ASSERT_EQ(b_ip->Value(0), 0xc6336402U);
        ASSERT_EQ(a_port->Value(0), 41000);
        ASSERT_EQ(b_port->Value(0), 443);
        ASSERT_EQ(first_ns->Value(0), 1'000'000'000);
        ASSERT_EQ(last_ns->Value(0), 1'000'000'000);

        const auto packets_ab = std::dynamic_pointer_cast<arrow::UInt64Array>(batch->GetColumnByName("packets_ab"));
        const auto packets_ba = std::dynamic_pointer_cast<arrow::UInt64Array>(batch->GetColumnByName("packets_ba"));
        const auto wire_bytes_ab =
            std::dynamic_pointer_cast<arrow::UInt64Array>(batch->GetColumnByName("wire_bytes_ab"));
        const auto wire_bytes_ba =
            std::dynamic_pointer_cast<arrow::UInt64Array>(batch->GetColumnByName("wire_bytes_ba"));
        const auto protocol_status =
            std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("protocol_status"));
        const auto protocol_id = std::dynamic_pointer_cast<arrow::UInt16Array>(batch->GetColumnByName("protocol_id"));
        const auto protocol_sub_id =
            std::dynamic_pointer_cast<arrow::UInt16Array>(batch->GetColumnByName("protocol_sub_id"));
        const auto protocol_name = std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("protocol"));
        const auto end_reason = std::dynamic_pointer_cast<arrow::StringArray>(batch->GetColumnByName("end_reason"));
        ASSERT_TRUE(packets_ab && packets_ba && wire_bytes_ab && wire_bytes_ba && protocol_status && protocol_id &&
                    protocol_sub_id && protocol_name && end_reason);
        ASSERT_EQ(packets_ab->Value(0), 1);
        ASSERT_EQ(packets_ba->Value(0), 0);
        ASSERT_EQ(wire_bytes_ab->Value(0), MakeSchedulerE2eTcpRstPacket().size());
        ASSERT_EQ(wire_bytes_ba->Value(0), 0);
        ASSERT_EQ(protocol_status->GetString(0), "unknown");
        ASSERT_TRUE(protocol_id->IsNull(0));
        ASSERT_TRUE(protocol_sub_id->IsNull(0));
        ASSERT_TRUE(protocol_name->IsNull(0));
        ASSERT_EQ(end_reason->GetString(0), "closed");

        // Bind the operator-stage predicate to the declared foreground Schema.
        const std::string default_dataframe = "scheduler_npm_defaults";
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM " + input_namespace +
                               " USING npm.basic WITH observing='basic_ipv4' WHERE session_id > 0 INTO dataframe." +
                               default_dataframe),
                       rsp),
                  error::OK);
        auto default_output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(default_dataframe.c_str()));
        ASSERT_TRUE(default_output != nullptr);
        DataFrame default_result;
        ASSERT_EQ(default_output->Read(&default_result), 0);
        const auto default_batch = default_result.ToArrow();
        ASSERT_TRUE(default_batch != nullptr && default_batch->num_rows() == 1);
        const auto default_domains =
            std::dynamic_pointer_cast<arrow::UInt64Array>(default_batch->GetColumnByName("observation_domain_id"));
        ASSERT_TRUE(default_domains != nullptr);
        ASSERT_EQ(default_domains->Value(0), 0);
        ASSERT_EQ(registry->Unregister(default_dataframe.c_str()), 0);

        const auto projected_rc = exec(
            "",
            MakeReq(
                "SELECT a_port,session_id FROM " + input_namespace +
                " USING npm.basic WITH observing='basic_ipv4' WHERE packets_ab > 0 INTO dataframe.projected_entity"),
            rsp);
        ASSERT_EQ(projected_rc, error::OK);
        dataset::Json projection_result;
        projection_result.Parse(rsp.c_str());
        const auto& foreground = projection_result["contract_checks"][0]["outputs"][0];
        ASSERT_TRUE(foreground["output_check"] == "matched" && !dataset::Get(foreground, "binding_ref").empty());
        const auto& fields = foreground["snapshot"]["fields"];
        ASSERT_TRUE(fields.Size() == 2 && fields[0]["name"] == "a_port" && fields[1]["name"] == "session_id");
        ASSERT_TRUE(foreground["expected_fields"] == fields);
        const auto projected = read_frame("projected_entity");
        ASSERT_EQ(projected->num_columns(), 2);
        ASSERT_TRUE(projected->column(0)->Equals(*batch->GetColumnByName("a_port")));
        ASSERT_TRUE(projected->column(1)->Equals(*batch->GetColumnByName("session_id")));

        const std::string parameters_basic_dataframe_name = "scheduler_npm_basic_parameters";
        const std::string parameters_basic =
            R"({"schema_version":1,"core":{"labeling":"@latest"},)"
            R"("session":{"max_tcp_ranges_per_direction":"ignored"},"http1":{"future":null}})";
        pcap_protocol.Reset();
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq(make_npm_parameters_sql(parameters_basic_dataframe_name, parameters_basic)), rsp),
                  error::OK);
        auto parameters_basic_output =
            std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(parameters_basic_dataframe_name.c_str()));
        ASSERT_TRUE(parameters_basic_output != nullptr);
        DataFrame parameters_basic_result;
        ASSERT_EQ(parameters_basic_output->Read(&parameters_basic_result), 0);
        const auto parameters_basic_batch = parameters_basic_result.ToArrow();
        ASSERT_TRUE(parameters_basic_batch != nullptr);
        AssertSchedulerE2eNpmBasicSchema(parameters_basic_batch->schema());
        ASSERT_TRUE(parameters_basic_batch->schema()->Equals(*batch->schema(), true));
        ASSERT_EQ(parameters_basic_batch->num_rows(), batch->num_rows());
        for (int column = 0; column < batch->num_columns(); ++column) {
            if (batch->schema()->field(column)->name() != "observed_at")
                ASSERT_TRUE(parameters_basic_batch->column(column)->Equals(*batch->column(column)));
        }
        ASSERT_EQ(pcap_protocol.layer_calls, 1);
        ASSERT_EQ(registry->Unregister(parameters_basic_dataframe_name.c_str()), 0);

        const std::string session_dataframe_name = "scheduler_npm_session";
        pcap_protocol.Reset();
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(make_npm_session_sql(session_dataframe_name)), rsp),
                  error::OK);

        rapidjson::Document session_completed;
        session_completed.Parse(rsp.c_str());
        ASSERT_TRUE(!session_completed.HasParseError() && session_completed.IsObject());
        ASSERT_TRUE(session_completed.HasMember("status") && session_completed["status"].IsString());
        ASSERT_EQ(std::string(session_completed["status"].GetString()), "completed");
        ASSERT_TRUE(session_completed.HasMember("rows") && session_completed["rows"].IsInt64());
        ASSERT_EQ(session_completed["rows"].GetInt64(), 1);
        ASSERT_TRUE(session_completed.HasMember("result_row_count") && session_completed["result_row_count"].IsInt64());
        ASSERT_EQ(session_completed["result_row_count"].GetInt64(), 1);
        ASSERT_TRUE(session_completed.HasMember("result_target") && session_completed["result_target"].IsString());
        ASSERT_EQ(std::string(session_completed["result_target"].GetString()), "dataframe." + session_dataframe_name);
        ASSERT_EQ(pcap_protocol.layer_calls, 1);

        auto session_output =
            std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(session_dataframe_name.c_str()));
        ASSERT_TRUE(session_output != nullptr);
        DataFrame session_result;
        ASSERT_EQ(session_output->Read(&session_result), 0);
        const auto session_batch = session_result.ToArrow();
        ASSERT_TRUE(session_batch != nullptr);
        ASSERT_EQ(session_batch->num_rows(), 1);
        AssertSchedulerE2eNpmSessionSchema(session_batch->schema());

        const auto session_revision =
            std::dynamic_pointer_cast<arrow::UInt64Array>(session_batch->GetColumnByName("revision"));
        const auto session_final =
            std::dynamic_pointer_cast<arrow::BooleanArray>(session_batch->GetColumnByName("is_final"));
        const auto duration_ns =
            std::dynamic_pointer_cast<arrow::Int64Array>(session_batch->GetColumnByName("duration_ns"));
        const auto rate_status =
            std::dynamic_pointer_cast<arrow::StringArray>(session_batch->GetColumnByName("rate_status"));
        const auto handshake_status =
            std::dynamic_pointer_cast<arrow::StringArray>(session_batch->GetColumnByName("tcp_handshake_status"));
        const auto rtt_status =
            std::dynamic_pointer_cast<arrow::StringArray>(session_batch->GetColumnByName("tcp_rtt_status"));
        const auto retransmission_status =
            std::dynamic_pointer_cast<arrow::StringArray>(session_batch->GetColumnByName("tcp_retransmission_status"));
        const auto measurement_flags =
            std::dynamic_pointer_cast<arrow::UInt32Array>(session_batch->GetColumnByName("measurement_flags"));
        const auto session_end_reason =
            std::dynamic_pointer_cast<arrow::StringArray>(session_batch->GetColumnByName("end_reason"));
        ASSERT_TRUE(session_revision && session_final && duration_ns && rate_status && handshake_status && rtt_status &&
                    retransmission_status && measurement_flags && session_end_reason);
        ASSERT_EQ(session_revision->Value(0), 1);
        ASSERT_TRUE(session_final->Value(0));
        ASSERT_EQ(duration_ns->Value(0), 0);
        ASSERT_EQ(rate_status->GetString(0), "insufficient_span");
        ASSERT_EQ(handshake_status->GetString(0), "not_observed");
        ASSERT_EQ(rtt_status->GetString(0), "no_sample");
        ASSERT_EQ(retransmission_status->GetString(0), "valid");
        ASSERT_EQ(measurement_flags->Value(0), 1);
        ASSERT_EQ(session_end_reason->GetString(0), "closed");

        const std::string parameters_session_dataframe_name = "scheduler_npm_session_parameters";
        const std::string parameters_session = R"({"schema_version":1,"session":{"max_tcp_ranges_per_direction":1024},)"
                                               R"("future_protocol":{"setting":null}})";
        pcap_protocol.Reset();
        ASSERT_EQ(
            exec("/scheduler/batch/execute",
                 MakeReq(make_npm_session_parameters_sql(parameters_session_dataframe_name, parameters_session)), rsp),
            error::OK);
        auto parameters_session_output =
            std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(parameters_session_dataframe_name.c_str()));
        ASSERT_TRUE(parameters_session_output != nullptr);
        DataFrame parameters_session_result;
        ASSERT_EQ(parameters_session_output->Read(&parameters_session_result), 0);
        const auto parameters_session_batch = parameters_session_result.ToArrow();
        ASSERT_TRUE(parameters_session_batch != nullptr);
        AssertSchedulerE2eNpmSessionSchema(parameters_session_batch->schema());
        ASSERT_TRUE(parameters_session_batch->Equals(*session_batch));
        ASSERT_EQ(pcap_protocol.layer_calls, 1);
        ASSERT_EQ(registry->Unregister(parameters_session_dataframe_name.c_str()), 0);

        const auto assert_npm_config_failure = [&](const std::string& destination, const std::string& invalid_sql,
                                                   const std::string& field_path) {
            pcap_protocol.Reset();
            ASSERT_TRUE(exec("/scheduler/batch/execute", MakeReq(invalid_sql), rsp) != error::OK);
            rapidjson::Document failure;
            failure.Parse(rsp.c_str());
            ASSERT_TRUE(!failure.HasParseError() && failure.HasMember("error"));
            ASSERT_EQ(std::string(failure["error"]["code"].GetString()), "CONTRACT_INCOMPATIBLE");
            const auto& checks = failure["error"]["details"]["checks"];
            ASSERT_TRUE(checks.IsArray() && checks.Size() == 1);
            const auto& reasons = checks[0]["reasons"];
            ASSERT_TRUE(reasons.IsArray() && reasons.Size() == 1);
            ASSERT_EQ(std::string(reasons[0]["code"].GetString()), "CONTRACT_INCOMPATIBLE");
            ASSERT_EQ(std::string(reasons[0]["pointer"].GetString()), field_path);
            ASSERT_TRUE(registry->Get(destination.c_str()) == nullptr);
            ASSERT_EQ(pcap_protocol.layer_calls, 0);
        };
        const std::string invalid_core_destination = "scheduler_npm_invalid_core";
        assert_npm_config_failure(invalid_core_destination,
                                  make_npm_parameters_sql(invalid_core_destination,
                                                          R"({"schema_version":1,"core":{"max_active_sessions":"1"}})"),
                                  "/parameters/core/max_active_sessions");
        const std::string invalid_session_destination = "scheduler_npm_invalid_session";
        assert_npm_config_failure(
            invalid_session_destination,
            make_npm_session_parameters_sql(invalid_session_destination,
                                            R"({"schema_version":1,"session":{"max_tcp_ranges_per_direction":7}})"),
            "/parameters/session/max_tcp_ranges_per_direction");
        const std::string conflict_destination = "scheduler_npm_flat_field_rejected";
        const std::string conflict_sql =
            "SELECT * FROM " + input_namespace + " USING npm.basic WITH input_namespace='" + input_namespace +
            "',source_domains='0:77',observing='basic_ipv4',run_mode='offline',parameters='" +
            R"({"schema_version":1})" + "' INTO dataframe." + conflict_destination;
        assert_npm_config_failure(conflict_destination, conflict_sql, "/parameters/run_mode");
        ASSERT_EQ(registry->Unregister(session_dataframe_name.c_str()), 0);

        ASSERT_EQ(registry->Unregister(dataframe_name.c_str()), 0);
        ASSERT_EQ(deactivate("/operators/deactivate", plugin_request, rsp), error::OK);
        CppOperatorCapabilityLease missing_lease;
        ASSERT_TRUE(capability_registry->Acquire("npm", "basic", IID_BLOCK_TRANSFORM_OPERATOR, &missing_lease) != 0);
        ASSERT_TRUE(missing_lease.capability == nullptr && !missing_lease.lifetime);
        assert_npm_unavailable("npm_after_deactivation");

        ASSERT_EQ(activate("/operators/activate", plugin_request, rsp), error::OK);
        ASSERT_EQ(binaddon_plugin->Stop(), 0);
        ASSERT_TRUE(capability_registry->Acquire("npm", "basic", IID_BLOCK_TRANSFORM_OPERATOR, &missing_lease) != 0);
        ASSERT_EQ(binaddon_plugin->Start(), 0);
        CppOperatorCapabilityLease recovered_lease;
        ASSERT_EQ(capability_registry->Acquire("npm", "basic", IID_BLOCK_TRANSFORM_OPERATOR, &recovered_lease), 0);
        recovered_lease = {};

        const std::string recovered_dataframe = "scheduler_npm_basic_recovered";
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(make_npm_sql(recovered_dataframe)), rsp), error::OK);
        auto recovered_output =
            std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(recovered_dataframe.c_str()));
        ASSERT_TRUE(recovered_output != nullptr);
        DataFrame recovered_result;
        ASSERT_EQ(recovered_output->Read(&recovered_result), 0);
        const auto recovered_batch = recovered_result.ToArrow();
        ASSERT_TRUE(recovered_batch != nullptr);
        ASSERT_EQ(recovered_batch->num_rows(), 1);
        AssertSchedulerE2eNpmBasicSchema(recovered_batch->schema());
        ASSERT_EQ(registry->Unregister(recovered_dataframe.c_str()), 0);

        ASSERT_EQ(deactivate("/operators/deactivate", plugin_request, rsp), error::OK);
        ASSERT_EQ(binaddon_plugin->Stop(), 0);
        ASSERT_EQ(binaddon_plugin->Start(), 0);
        ASSERT_TRUE(capability_registry->Acquire("npm", "basic", IID_BLOCK_TRANSFORM_OPERATOR, &missing_lease) != 0);
        assert_npm_unavailable("npm_deactivated_restart");
        ASSERT_EQ(delete_operator("/operators/delete", plugin_request, rsp), error::OK);
        ASSERT_EQ(detail("/operators/detail", plugin_request, rsp), error::NOT_FOUND);

        ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(channel_name), rsp), error::OK);
    }
    std::puts("[PASS] npm.basic dynamic plugin lifecycle and offline SQL E2E");
    {
        const std::string channel_name = "scheduler_pcap_error";
        std::string rsp;
        ASSERT_EQ(stream_add("/channels/stream/add", MakePcapSourceAddRequest(channel_name, pcap_error), rsp),
                  error::OK);

        pcap_protocol.Reset();
        block_operator.Reset();
        const std::string sql = "SELECT * FROM pcapfile." + channel_name + " USING test.packet_counter";
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq(sql), rsp), error::INTERNAL_ERROR);
        ASSERT_TRUE(rsp.find("\"status\":\"completed\"") == std::string::npos);
        rapidjson::Document failed;
        failed.Parse(rsp.c_str());
        ASSERT_TRUE(!failed.HasParseError() && failed.IsObject());
        ASSERT_TRUE(failed.HasMember("error_code") && failed["error_code"].IsString());
        ASSERT_EQ(std::string(failed["error_code"].GetString()), "OP_EXEC_FAIL");
        ASSERT_TRUE(failed.HasMember("error_stage") && failed["error_stage"].IsString());
        ASSERT_EQ(std::string(failed["error_stage"].GetString()), "execute");
        ASSERT_EQ(pcap_protocol.layer_calls, 1);
        ASSERT_EQ(block_operator.init_calls, 1);
        ASSERT_EQ(block_operator.schema_calls, 1);
        ASSERT_TRUE(block_operator.schema_matches_packet);
        ASSERT_EQ(block_operator.process_calls, 1);
        ASSERT_EQ(block_operator.flush_calls, 0);
        ASSERT_EQ(block_operator.rows_seen, 1);
        ASSERT_EQ(block_operator.sequences, std::vector<uint64_t>({0}));
        ASSERT_EQ(block_operator.raw_packets, std::vector<std::string>({std::string("\x01\x02\x03\x04", 4)}));

        ASSERT_EQ(stream_remove("/channels/stream/remove", MakePcapSourceRemoveRequest(channel_name), rsp), error::OK);
    }
    std::puts("[PASS] npm-offline-import Scheduler pcapfile E2E");

    // T17a: SQL classify 返回批/流类型
    {
        std::string rsp;
        ASSERT_EQ(sql_classify("/scheduler/sql/classify",
                               MakeReq("SELECT * FROM sqlite.local.src INTO dataframe.classify_batch"), rsp),
                  error::OK);
        rapidjson::Document batch_doc;
        batch_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!batch_doc.HasParseError() && batch_doc.IsObject());
        ASSERT_TRUE(batch_doc.HasMember("task_kind") && batch_doc["task_kind"].IsString());
        ASSERT_EQ(std::string(batch_doc["task_kind"].GetString()), "batch");

        {
            dataset::Json req, classification, plan;
            req.Parse(
                R"({"sql":"SELECT * FROM sqlite.local USING test.database_input WITH mode='poll' INTO sqlite.local","require_continuous":true})");
            ASSERT_EQ(sql_classify("", dataset::Encode(req), rsp), 0);
            classification.Parse(rsp.c_str());
            dataset::Json previous;
            previous.Parse(
                R"({"evidence":{"task_key":"test","run_id":"previous","config_hash":"verified","generation":11,"output":"checkpoint_committed"}})");
            previous.AddMember("bindings", classification["bindings"], previous.GetAllocator());
            req.AddMember("previous_run", previous.Move(), req.GetAllocator());
            ASSERT_EQ(sql_classify("", dataset::Encode(req), rsp), 0);
            plan.Parse(rsp.c_str());
            ASSERT_TRUE(plan.HasMember("recovery") && plan["recovery"]["expected_generation"] == 12 &&
                        !plan["recovery"].HasMember("restored_generation"));
            req["previous_run"]["evidence"]["output"].SetString("unknown");
            ASSERT_EQ(sql_classify("", dataset::Encode(req), rsp), 0);
            plan.Parse(rsp.c_str());
            ASSERT_TRUE(plan.HasMember("recovery_reason") && !plan.HasMember("recovery"));
            req["previous_run"]["evidence"]["output"].SetString("checkpoint_committed");
            req["previous_run"]["evidence"]["config_hash"].SetString("changed");
            ASSERT_EQ(sql_classify("", dataset::Encode(req), rsp), 0);
            plan.Parse(rsp.c_str());
            ASSERT_TRUE(plan.HasMember("recovery_reason") && !plan.HasMember("recovery"));
        }
        for (const auto& mode : {"snapshot", "poll", "finite_async"}) {
            const int before_created = database_input_provider.trace.created;
            const int before_released = database_input_provider.trace.task_released;
            ASSERT_EQ(
                sql_classify("/scheduler/sql/classify",
                             MakeReq(std::string("SELECT * FROM sqlite.local USING test.database_input WITH mode='") +
                                     mode + "' INTO dataframe.classify_db"),
                             rsp),
                error::OK);
            rapidjson::Document policy;
            policy.Parse(rsp.c_str());
            ASSERT_TRUE(!policy.HasParseError() && policy.HasMember("requires_async"));
            ASSERT_EQ(policy["requires_async"].GetBool(), std::string(mode) != "snapshot");
            ASSERT_EQ(database_input_provider.trace.created, before_created);
            ASSERT_EQ(database_input_provider.trace.task_released, before_released);
            auto durable_request =
                MakeReq(std::string("SELECT * FROM sqlite.local USING test.database_input WITH mode='") + mode +
                        "' INTO dataframe.classify_db");
            durable_request.insert(durable_request.size() - 1, ",\"require_continuous\":true");
            ASSERT_EQ(sql_classify("/scheduler/sql/classify", durable_request, rsp),
                      std::string(mode) == "poll" ? error::OK : error::BAD_REQUEST);
            if (std::string(mode) == "poll") {
                rapidjson::Document durable;
                durable.Parse(rsp.c_str());
                ASSERT_TRUE(durable["continuous"].GetBool() && durable["bindings"].IsObject());
            }
            ASSERT_EQ(database_input_provider.trace.created, before_created);
            ASSERT_EQ(database_input_provider.trace.task_released, before_released);
        }

        ASSERT_EQ(sql_classify("/scheduler/sql/classify",
                               MakeReq("SELECT * FROM tcp_session_mock.tcp_src USING builtin.tcp_service_merge_stream "
                                       "INTO dataframe.classify_stream"),
                               rsp),
                  error::OK);
        rapidjson::Document stream_doc;
        stream_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!stream_doc.HasParseError() && stream_doc.IsObject());
        ASSERT_TRUE(stream_doc.HasMember("task_kind") && stream_doc["task_kind"].IsString());
        ASSERT_EQ(std::string(stream_doc["task_kind"].GetString()), "stream");
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);
        const auto polls_before = capture_fixture.poll_capture_calls;
        for (const auto& entry : std::vector<std::pair<std::string, int>>{
                 {"SELECT * FROM sqlite.local.src", error::BAD_REQUEST},
                 {"SELECT * FROM capturetest.live INTO dataframe.durable_packets", error::OK},
                 {"SELECT * FROM tcp_session_mock.tcp_src USING builtin.tcp_service_merge_stream INTO dataframe.probe",
                  error::BAD_REQUEST},
                 {"SELECT * FROM ring.in USING builtin.passthrough_stream INTO dataframe.durable_probe", error::OK}}) {
            auto request = MakeReq(entry.first);
            request.insert(request.size() - 1, ",\"require_continuous\":true");
            ASSERT_EQ(sql_classify("/scheduler/sql/classify", request, rsp), entry.second);
        }
        ASSERT_EQ(capture_fixture.poll_capture_calls, polls_before);
    }
    std::puts("[PASS] T17a");

    // T17b: Stream 通道定义元数据查询
    {
        std::string rsp;
        ASSERT_EQ(stream_definitions_query("/channels/stream/definitions/query", "{}", rsp), error::OK);
        rapidjson::Document doc;
        doc.Parse(rsp.c_str());
        ASSERT_TRUE(!doc.HasParseError() && doc.IsObject());
        ASSERT_TRUE(doc.HasMember("definitions") && doc["definitions"].IsArray());

        bool found_ring = false;
        bool found_stream_hub = false;
        for (const auto& item : doc["definitions"].GetArray()) {
            ASSERT_TRUE(item.IsObject());
            ASSERT_TRUE(item.HasMember("channel_type") && item["channel_type"].IsString());
            ASSERT_TRUE(item.HasMember("display_name") && item["display_name"].IsString());
            ASSERT_TRUE(item.HasMember("allowed_roles") && item["allowed_roles"].IsArray());
            ASSERT_TRUE(item.HasMember("option_schema") && item["option_schema"].IsArray());
            const std::string channel_type = item["channel_type"].GetString();
            if (channel_type == "ring") found_ring = true;
            if (channel_type == "stream_hub") found_stream_hub = true;
        }
        ASSERT_TRUE(found_ring);
        ASSERT_TRUE(found_stream_hub);
    }
    std::puts("[PASS] T17b");

    // T18: INTO dataframe.result 后可通过 Registry 读取
    {
        std::string rsp;
        int32_t rc =
            exec("/scheduler/batch/execute", MakeReq("SELECT * FROM sqlite.local.src INTO dataframe.result"), rsp);
        ASSERT_EQ(rc, error::OK);
        auto ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("result"));
        ASSERT_TRUE(ch != nullptr);
        ASSERT_EQ(QueryCount(db, "SELECT * FROM src"), 3);
    }
    std::puts("[PASS] T18");

    // T19: FROM dataframe.result INTO sqlite.local.t2
    {
        std::string rsp;
        int32_t rc =
            exec("/scheduler/batch/execute", MakeReq("SELECT * FROM dataframe.result INTO sqlite.local.t2"), rsp);
        ASSERT_EQ(rc, error::OK);
        ASSERT_EQ(QueryCount(db, "SELECT * FROM t2"), 3);
    }
    std::puts("[PASS] T19");

    // T20: FROM dataframe.<不存在> 返回 NOT_FOUND
    {
        std::string rsp;
        int32_t rc =
            exec("/scheduler/batch/execute", MakeReq("SELECT * FROM dataframe.not_exists INTO sqlite.local.t3"), rsp);
        ASSERT_EQ(rc, error::NOT_FOUND);
    }
    std::puts("[PASS] T20");

    // T21: INTO dataframe.result 覆盖语义（第二次覆盖第一次）
    {
        std::string rsp;
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.src WHERE id <= 2 INTO dataframe.result"), rsp),
                  error::OK);
        auto ch1 = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("result"));
        ASSERT_TRUE(ch1 != nullptr);

        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.src WHERE id > 2 INTO dataframe.result"), rsp),
                  error::OK);
        auto ch2 = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("result"));
        ASSERT_TRUE(ch2 != nullptr);

        DataFrame out;
        ASSERT_EQ(ch2->Read(&out), 0);
        ASSERT_EQ(out.RowCount(), 1);
    }
    std::puts("[PASS] T21");

    // T22: 无 INTO 的匿名结果行为不变（仅响应返回，不落入 Registry 新名称）
    {
        std::string rsp;
        size_t before = 0;
        registry->List([&](const char*, std::shared_ptr<IChannel>) { ++before; });
        ASSERT_EQ(exec("/scheduler/batch/execute", MakeReq("SELECT * FROM sqlite.local.src"), rsp), error::OK);
        rapidjson::Document doc;
        doc.Parse(rsp.c_str());
        ASSERT_TRUE(!doc.HasParseError() && doc.IsObject());
        ASSERT_TRUE(doc.HasMember("rows"));
        ASSERT_TRUE(doc.HasMember("result_row_count"));
        ASSERT_EQ(doc["rows"].GetInt64(), 3);
        ASSERT_EQ(doc["result_row_count"].GetInt64(), 3);
        size_t after = 0;
        registry->List([&](const char*, std::shared_ptr<IChannel>) { ++after; });
        ASSERT_EQ(after, before);
    }
    std::puts("[PASS] T22");

    // T23: 跨通道链路 + 内置算子 passthrough
    {
        std::string activate_rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough"})", activate_rsp), error::OK);

        std::string rsp;
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.src USING builtin.passthrough INTO dataframe.out"), rsp),
                  error::OK);
        ASSERT_TRUE(std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("out")) != nullptr);
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM dataframe.out INTO sqlite.local.t_passthrough"), rsp),
                  error::OK);
        ASSERT_EQ(QueryCount(db, "SELECT * FROM t_passthrough"), 3);
    }
    std::puts("[PASS] T23");

    {
        const std::string query =
            "/* leading */ SELECT 'FROM a; INTO b' AS label, CASE WHEN s.id>0 THEN abs(s.id\n + 1) ELSE 0 END "
            "AS adjusted FROM sqlite.local.\"src\" s JOIN src AS other USING (id) "
            "USING builtin.passthrough WHERE adjusted > 2 THEN builtin.passthrough WHERE adjusted < 4 INTO dataframe.";
        std::string response;
        ASSERT_EQ(sql_classify("", MakeReq(query + "native_sync;"), response), error::OK);
        ASSERT_EQ(exec("", MakeReq(query + "native_sync;"), response), error::OK);
        auto verify = [&](const char* name) {
            auto result = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(name));
            DataFrame frame;
            ASSERT_TRUE(result && result->Read(&frame) == 0 && frame.RowCount() == 1);
            auto batch = frame.ToArrow();
            ASSERT_EQ(batch->column(0)->GetScalar(0).ValueOrDie()->ToString(), "FROM a; INTO b");
            ASSERT_EQ(batch->column(1)->GetScalar(0).ValueOrDie()->ToString(), "3");
        };
        verify("native_sync");
        const std::string summary = "SELECT AVG(id) AS mean FROM sqlite.local.src WHERE id >= 2";
        ASSERT_EQ(sql_classify("", MakeReq(summary), response), error::OK);
        ASSERT_EQ(exec("", MakeReq(summary + " INTO dataframe.summary_sync"), response), error::OK);
        auto verify_summary = [&](const char* name) {
            auto result = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(name));
            DataFrame frame;
            ASSERT_TRUE(result && result->Read(&frame) == 0 && frame.RowCount() == 1);
            auto mean = std::dynamic_pointer_cast<arrow::DoubleArray>(frame.ToArrow()->GetColumnByName("mean"));
            ASSERT_TRUE(mean && mean->Value(0) == 2.5);
        };
        verify_summary("summary_sync");
        auto submit = FindRouteHandler(loader, "POST", "/scheduler/batch/submit");
        auto status = FindRouteHandler(loader, "POST", "/scheduler/batch/status");
        dataset::Json request(rapidjson::kObjectType);
        ASSERT_EQ(submit("", R"({"runtime_task_id":"bad id","sql_text":"SELECT * FROM sqlite.local.src"})", response),
                  error::BAD_REQUEST);
        dataset::Set(request, "runtime_task_id", "native_batch", request.GetAllocator());
        const auto identity = dataset::Encode(request);
        dataset::Set(request, "sql_text",
                     query +
                         "native_async; SELECT * FROM sqlite.local.src WHERE id=2 "
                         "INTO dataframe.native_second; " +
                         summary + " HAVING COUNT(*) > 0 INTO dataframe.summary_async;",
                     request.GetAllocator());
        ASSERT_EQ(submit("", dataset::Encode(request), response), error::OK);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            ASSERT_EQ(status("", identity, response), error::OK);
            dataset::Json progress;
            progress.Parse(response.c_str());
            ASSERT_EQ(progress["sql_count"].GetInt(), 3);
            const auto state = dataset::Get(progress, "status");
            if (state == "completed") break;
            ASSERT_TRUE(state == "pending" || state == "running");
            ASSERT_TRUE(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        verify("native_async");
        verify_summary("summary_async");
        ASSERT_TRUE(registry->Get("native_second") != nullptr);
        for (const char* sql : {"SELECT * FROM sqlite.unknown.src", "SELECT AVG(id) FROM sqlite.unknown.src",
                                "SELECT * FROM sqlite.local.src USING builtin.x THEN",
                                "SELECT * FROM sqlite.local.src JOIN sqlite.other.src USING (id)",
                                "SELECT * FROM sqlite.local.src USING (id)"}) {
            ASSERT_TRUE(sql_classify("", MakeReq(sql), response) != error::OK);
            ASSERT_TRUE(exec("", MakeReq(sql), response) != error::OK);
        }
        ASSERT_TRUE(exec("", MakeReq("SELECT missing_column FROM sqlite.local.src INTO dataframe.native_failed"),
                         response) != error::OK);
        dataset::Json failed;
        failed.Parse(response.c_str());
        ASSERT_EQ(dataset::Get(failed, "error_stage"), "execute");
        ASSERT_TRUE(registry->Get("native_failed") == nullptr);
    }

    // T24: 去激活仅阻止新任务，不中断已 running 任务
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough"})", rsp), error::OK);

        int32_t running_rc = error::INTERNAL_ERROR;
        std::thread worker([&]() {
            std::string local_rsp;
            running_rc = exec("/scheduler/batch/execute",
                              MakeReq("SELECT * FROM sqlite.local.src USING builtin.passthrough "
                                      "WITH delay_ms=800 INTO dataframe.running_out"),
                              local_rsp);
        });

        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        ASSERT_EQ(deactivate("/operators/deactivate", R"({"name":"builtin.passthrough"})", rsp), error::OK);

        worker.join();
        ASSERT_EQ(running_rc, error::OK);
        ASSERT_TRUE(std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("running_out")) != nullptr);

        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.src USING builtin.passthrough INTO dataframe.blocked"), rsp),
                  error::CONFLICT);
    }
    std::puts("[PASS] T24");

    // T25: 双算子串行链路成功（每个算子独立 WITH）
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough"})", rsp), error::OK);
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.src "
                               "USING builtin.passthrough WITH delay_ms=10 "
                               "THEN builtin.passthrough WITH delay_ms=0 "
                               "INTO dataframe.chain_ok"),
                       rsp),
                  error::OK);
        auto ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("chain_ok"));
        ASSERT_TRUE(ch != nullptr);
        DataFrame out;
        ASSERT_EQ(ch->Read(&out), 0);
        ASSERT_EQ(out.RowCount(), 3);
    }
    std::puts("[PASS] T25");

    // T26: 双算子链第 2 步失败（独立 WITH 不复用）
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough"})", rsp), error::OK);
        size_t before_cnt = 0;
        registry->List([&](const char*, std::shared_ptr<IChannel>) { ++before_cnt; });
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM sqlite.local.src "
                                  "USING builtin.passthrough WITH force_fail=0 "
                                  "THEN builtin.passthrough WITH force_fail=1 "
                                  "INTO dataframe.chain_fail"),
                          rsp);
        ASSERT_EQ(rc, error::INTERNAL_ERROR);
        ASSERT_TRUE(std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("chain_fail")) == nullptr);

        size_t after_cnt = 0;
        registry->List([&](const char*, std::shared_ptr<IChannel>) { ++after_cnt; });
        ASSERT_EQ(after_cnt, before_cnt);  // 失败后不应新增/泄漏具名通道

        // 失败后再次执行，验证执行器状态未污染
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.src "
                               "USING builtin.passthrough WITH force_fail=0 "
                               "THEN builtin.passthrough WITH force_fail=0 "
                               "INTO dataframe.chain_after_fail"),
                       rsp),
                  error::OK);
        ASSERT_TRUE(std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("chain_after_fail")) != nullptr);
    }
    std::puts("[PASS] T26");

    // T27: 多源 + USING builtin.passthrough 走统一多输入入口（默认回退到首输入）
    {
        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM dataframe.result,dataframe.out "
                                  "USING builtin.passthrough INTO dataframe.multi_ok"),
                          rsp);
        ASSERT_EQ(rc, error::OK);
        auto ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("multi_ok"));
        ASSERT_TRUE(ch != nullptr);

        DataFrame out;
        ASSERT_EQ(ch->Read(&out), 0);
        ASSERT_EQ(out.RowCount(), 1);  // dataframe.result 在 T21 被覆盖为 1 行
        ASSERT_EQ(std::get<int64_t>(out.GetRow(0)[0]), 3);
    }
    std::puts("[PASS] T27");

    // T28: 多源无 USING 算子应报 BAD_REQUEST
    {
        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM dataframe.result,dataframe.out INTO dataframe.multi_no_op"), rsp);
        ASSERT_EQ(rc, error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("multi-source FROM requires USING operator") != std::string::npos);
    }
    std::puts("[PASS] T28");

    // T29: 多源包含非 dataframe.* 应报 BAD_REQUEST
    {
        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM sqlite.local.src,dataframe.result "
                                  "USING builtin.passthrough INTO dataframe.multi_mixed"),
                          rsp);
        ASSERT_EQ(rc, error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("multi-source FROM only supports dataframe.* in Sprint 10") != std::string::npos);
    }
    std::puts("[PASS] T29");

    // T30: 阶段过滤语法在 parser 层明确拒绝多 source 的 source-stage WHERE。
    {
        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM dataframe.result,dataframe.out "
                                  "WHERE id > 1 USING builtin.passthrough INTO dataframe.multi_where"),
                          rsp);
        ASSERT_EQ(rc, error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("source-stage WHERE does not support multiple sources") != std::string::npos);
    }
    std::puts("[PASS] T30");

    // T31: INTO 非法目标（未限定名）应报 BAD_REQUEST
    {
        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute", MakeReq("SELECT * FROM sqlite.local.src INTO t2"), rsp);
        ASSERT_EQ(rc, error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("invalid INTO destination") != std::string::npos);
    }
    std::puts("[PASS] T31");

    // T32: 激活 concat/hstack
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.concat"})", rsp), error::OK);
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.hstack"})", rsp), error::OK);
    }
    std::puts("[PASS] T32");

    // T33: concat 成功（按行合并）
    {
        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM dataframe.out,dataframe.chain_ok "
                                  "USING builtin.concat INTO dataframe.concat_ok"),
                          rsp);
        ASSERT_EQ(rc, error::OK);
        auto ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("concat_ok"));
        ASSERT_TRUE(ch != nullptr);

        DataFrame out;
        ASSERT_EQ(ch->Read(&out), 0);
        ASSERT_EQ(out.RowCount(), 6);
        ASSERT_EQ(out.GetSchema().size(), 3u);
    }
    std::puts("[PASS] T33");

    // T34: concat schema 不兼容应失败
    {
        std::string rsp;
        ASSERT_EQ(
            exec("/scheduler/batch/execute", MakeReq("SELECT id FROM sqlite.local.src INTO dataframe.only_id"), rsp),
            error::OK);

        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM dataframe.out,dataframe.only_id "
                                  "USING builtin.concat INTO dataframe.concat_bad"),
                          rsp);
        ASSERT_EQ(rc, error::INTERNAL_ERROR);
        ASSERT_TRUE(rsp.find("concat schema mismatch") != std::string::npos);
    }
    std::puts("[PASS] T34");

    // T35: hstack 成功（按列合并）
    {
        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM dataframe.out,dataframe.chain_ok "
                                  "USING builtin.hstack INTO dataframe.hstack_ok"),
                          rsp);
        ASSERT_EQ(rc, error::OK);
        auto ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("hstack_ok"));
        ASSERT_TRUE(ch != nullptr);

        DataFrame out;
        ASSERT_EQ(ch->Read(&out), 0);
        ASSERT_EQ(out.RowCount(), 3);
        ASSERT_EQ(out.GetSchema().size(), 6u);
    }
    std::puts("[PASS] T35");

    // T36: hstack 行数不一致应失败
    {
        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM dataframe.result,dataframe.out "
                                  "USING builtin.hstack INTO dataframe.hstack_bad"),
                          rsp);
        ASSERT_EQ(rc, error::INTERNAL_ERROR);
        ASSERT_TRUE(rsp.find("hstack row count mismatch") != std::string::npos);
    }
    std::puts("[PASS] T36");

    // T37: concat 覆盖多类型（INT32/INT64/FLOAT/DOUBLE/STRING/BOOL）
    {
        auto build_typed_channel = [&](const char* name, int32_t base) {
            auto ch = std::make_shared<DataFrameChannel>("dataframe", name);
            ch->Open();

            DataFrame df;
            df.SetSchema({
                {"c_i32", DataType::INT32, 0, ""},
                {"c_i64", DataType::INT64, 0, ""},
                {"c_f32", DataType::FLOAT, 0, ""},
                {"c_f64", DataType::DOUBLE, 0, ""},
                {"c_str", DataType::STRING, 0, ""},
                {"c_bool", DataType::BOOLEAN, 0, ""},
            });
            df.AppendRow({base + 1, int64_t(base + 1000), float(base + 0.5f), double(base + 0.25),
                          std::string("n") + std::to_string(base + 1), true});
            df.AppendRow({base + 2, int64_t(base + 2000), float(base + 1.5f), double(base + 1.25),
                          std::string("n") + std::to_string(base + 2), false});
            ASSERT_EQ(ch->Write(&df), 0);

            (void)registry->Unregister(name);
            ASSERT_EQ(registry->Register(name, std::static_pointer_cast<IChannel>(ch)), 0);
        };

        build_typed_channel("typed_a", 10);
        build_typed_channel("typed_b", 20);

        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM dataframe.typed_a,dataframe.typed_b "
                                  "USING builtin.concat INTO dataframe.concat_types"),
                          rsp);
        ASSERT_EQ(rc, error::OK);
        auto ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("concat_types"));
        ASSERT_TRUE(ch != nullptr);

        DataFrame out;
        ASSERT_EQ(ch->Read(&out), 0);
        ASSERT_EQ(out.RowCount(), 4);
        auto schema = out.GetSchema();
        ASSERT_EQ(schema.size(), size_t(6));
        ASSERT_EQ(schema[0].type, DataType::INT32);
        ASSERT_EQ(schema[1].type, DataType::INT64);
        ASSERT_EQ(schema[2].type, DataType::FLOAT);
        ASSERT_EQ(schema[3].type, DataType::DOUBLE);
        ASSERT_EQ(schema[4].type, DataType::STRING);
        ASSERT_EQ(schema[5].type, DataType::BOOLEAN);

        auto row3 = out.GetRow(3);
        ASSERT_EQ(std::get<int32_t>(row3[0]), 22);
        ASSERT_EQ(std::get<int64_t>(row3[1]), 2020);
        ASSERT_EQ(std::get<std::string>(row3[4]), "n22");
        ASSERT_EQ(std::get<bool>(row3[5]), false);
    }
    std::puts("[PASS] T37");

    // T38: hstack 覆盖多类型（按列合并）
    {
        auto left = std::make_shared<DataFrameChannel>("dataframe", "hleft");
        auto right = std::make_shared<DataFrameChannel>("dataframe", "hright");
        left->Open();
        right->Open();

        DataFrame ldf;
        ldf.SetSchema({
            {"a_i32", DataType::INT32, 0, ""},
            {"a_str", DataType::STRING, 0, ""},
            {"a_bool", DataType::BOOLEAN, 0, ""},
        });
        ldf.AppendRow({int32_t(1), std::string("x"), true});
        ldf.AppendRow({int32_t(2), std::string("y"), false});
        ASSERT_EQ(left->Write(&ldf), 0);

        DataFrame rdf;
        rdf.SetSchema({
            {"b_i64", DataType::INT64, 0, ""},
            {"b_f32", DataType::FLOAT, 0, ""},
            {"b_f64", DataType::DOUBLE, 0, ""},
        });
        rdf.AppendRow({int64_t(100), float(1.5f), double(10.25)});
        rdf.AppendRow({int64_t(200), float(2.5f), double(20.25)});
        ASSERT_EQ(right->Write(&rdf), 0);

        (void)registry->Unregister("hleft");
        (void)registry->Unregister("hright");
        ASSERT_EQ(registry->Register("hleft", std::static_pointer_cast<IChannel>(left)), 0);
        ASSERT_EQ(registry->Register("hright", std::static_pointer_cast<IChannel>(right)), 0);

        std::string rsp;
        int32_t rc = exec("/scheduler/batch/execute",
                          MakeReq("SELECT * FROM dataframe.hleft,dataframe.hright "
                                  "USING builtin.hstack INTO dataframe.hstack_types"),
                          rsp);
        ASSERT_EQ(rc, error::OK);
        auto ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("hstack_types"));
        ASSERT_TRUE(ch != nullptr);

        DataFrame out;
        ASSERT_EQ(ch->Read(&out), 0);
        ASSERT_EQ(out.RowCount(), 2);
        auto schema = out.GetSchema();
        ASSERT_EQ(schema.size(), size_t(6));
        ASSERT_EQ(schema[0].type, DataType::INT32);
        ASSERT_EQ(schema[1].type, DataType::STRING);
        ASSERT_EQ(schema[2].type, DataType::BOOLEAN);
        ASSERT_EQ(schema[3].type, DataType::INT64);
        ASSERT_EQ(schema[4].type, DataType::FLOAT);
        ASSERT_EQ(schema[5].type, DataType::DOUBLE);

        auto row0 = out.GetRow(0);
        ASSERT_EQ(std::get<int32_t>(row0[0]), 1);
        ASSERT_EQ(std::get<std::string>(row0[1]), "x");
        ASSERT_EQ(std::get<bool>(row0[2]), true);
        ASSERT_EQ(std::get<int64_t>(row0[3]), 100);
    }
    std::puts("[PASS] T38");

    // T38A: batch execute 支持 dataframe -> stream
    {
        std::string rsp;
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.src INTO dataframe.df2stream_src"), rsp),
                  error::OK);

        auto* df_out = stream_factory->Get("ring", "df_out");
        ASSERT_TRUE(df_out != nullptr);

        while (true) {
            PollEvent ev = df_out->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        ASSERT_EQ(
            exec("/scheduler/batch/execute", MakeReq("SELECT * FROM dataframe.df2stream_src INTO ring.df_out"), rsp),
            error::OK);
        ASSERT_TRUE(rsp.find("\"status\":\"completed\"") != std::string::npos);

        int rows = 0;
        bool saw_eof = false;
        for (int i = 0; i < 200; ++i) {
            PollEvent ev = df_out->PollNext(10);
            if (ev.kind == PollEventKind::kData && ev.batch.data) {
                rows += static_cast<int>(ev.batch.data->num_rows());
            } else if (ev.kind == PollEventKind::kEof) {
                saw_eof = true;
                break;
            }
        }
        ASSERT_EQ(rows, 3);
        ASSERT_TRUE(saw_eof);
    }
    std::puts("[PASS] T38A");

    // T38B: dataframe_dispatch_stream 默认无参数 => range(auto) 平均分段
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.dataframe_dispatch_stream"})", rsp), error::OK);
        const std::string seed_name = "dispatch_seed_" + suffix;
        auto rebuild_dispatch_seed = [&](const std::string& df_name) {
            auto seed = std::make_shared<DataFrameChannel>("dataframe", df_name);
            ASSERT_EQ(seed->Open(), 0);
            DataFrame data;
            data.SetSchema({
                {"id", DataType::INT64, 0, ""},
                {"service_id", DataType::INT64, 0, ""},
            });
            for (int64_t i = 1; i <= 4; ++i) {
                ASSERT_EQ(data.AppendRow({i, 10 + (i - 1) / 2}), 0);
            }
            ASSERT_EQ(seed->Write(&data), 0);
            if (registry->Get(df_name.c_str())) {
                ASSERT_EQ(registry->Unregister(df_name.c_str()), 0);
            }
            ASSERT_EQ(registry->Register(df_name.c_str(), std::static_pointer_cast<IChannel>(seed)), 0);
        };
        rebuild_dispatch_seed(seed_name);

        const std::string hub_name = "dispatch_hub_auto_" + suffix;
        rapidjson::StringBuffer add_buf;
        rapidjson::Writer<rapidjson::StringBuffer> add_w(add_buf);
        add_w.StartObject();
        add_w.Key("type");
        add_w.String("stream_hub");
        add_w.Key("name");
        add_w.String(hub_name.c_str());
        add_w.Key("role");
        add_w.String("both");
        add_w.Key("options");
        add_w.StartObject();
        add_w.Key("mode");
        add_w.String("split");
        add_w.Key("partition_count");
        add_w.Int(4);
        add_w.Key("partition_ring_mode");
        add_w.String("spsc");
        add_w.Key("partition_ring_size");
        add_w.Int(256);
        add_w.EndObject();
        add_w.EndObject();
        ASSERT_EQ(stream_add("/channels/stream/add", add_buf.GetString(), rsp), error::OK);

        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM dataframe." + seed_name +
                               " USING builtin.dataframe_dispatch_stream INTO stream_hub." + hub_name),
                       rsp),
                  error::OK);

        auto* hub = stream_factory->Get("stream_hub", hub_name.c_str());
        ASSERT_TRUE(hub != nullptr);
        ASSERT_TRUE(hub->IsHubChannel());
        ASSERT_EQ(hub->HubPartitionCount(), size_t(4));

        for (size_t i = 0; i < 4; ++i) {
            auto p = hub->HubPartition(i);
            ASSERT_TRUE(p != nullptr);
            std::vector<int64_t> ids;
            ASSERT_TRUE(DrainStreamInt64Columns(p.get(), &ids));
            ASSERT_EQ(ids.size(), size_t(1));
            ASSERT_EQ(ids[0], static_cast<int64_t>(i + 1));
        }
    }
    std::puts("[PASS] T38B");

    // T38C: dataframe_dispatch_stream WITH field_name=... => hash
    {
        std::string rsp;
        const std::string seed_name = "dispatch_seed_" + suffix;
        auto seed = std::make_shared<DataFrameChannel>("dataframe", seed_name);
        ASSERT_EQ(seed->Open(), 0);
        DataFrame data;
        data.SetSchema({
            {"id", DataType::INT64, 0, ""},
            {"service_id", DataType::INT64, 0, ""},
        });
        for (int64_t i = 1; i <= 4; ++i) {
            ASSERT_EQ(data.AppendRow({i, 10 + (i - 1) / 2}), 0);
        }
        ASSERT_EQ(seed->Write(&data), 0);
        if (registry->Get(seed_name.c_str())) {
            ASSERT_EQ(registry->Unregister(seed_name.c_str()), 0);
        }
        ASSERT_EQ(registry->Register(seed_name.c_str(), std::static_pointer_cast<IChannel>(seed)), 0);

        const std::string hub_name = "dispatch_hub_hash_" + suffix;
        rapidjson::StringBuffer add_buf;
        rapidjson::Writer<rapidjson::StringBuffer> add_w(add_buf);
        add_w.StartObject();
        add_w.Key("type");
        add_w.String("stream_hub");
        add_w.Key("name");
        add_w.String(hub_name.c_str());
        add_w.Key("role");
        add_w.String("both");
        add_w.Key("options");
        add_w.StartObject();
        add_w.Key("mode");
        add_w.String("split");
        add_w.Key("partition_count");
        add_w.Int(4);
        add_w.Key("partition_ring_mode");
        add_w.String("spsc");
        add_w.Key("partition_ring_size");
        add_w.Int(256);
        add_w.EndObject();
        add_w.EndObject();
        ASSERT_EQ(stream_add("/channels/stream/add", add_buf.GetString(), rsp), error::OK);

        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM dataframe." + seed_name +
                               " USING builtin.dataframe_dispatch_stream WITH field_name=service_id INTO stream_hub." +
                               hub_name),
                       rsp),
                  error::OK);

        auto* hub = stream_factory->Get("stream_hub", hub_name.c_str());
        ASSERT_TRUE(hub != nullptr);
        ASSERT_TRUE(hub->IsHubChannel());
        ASSERT_EQ(hub->HubPartitionCount(), size_t(4));

        std::map<int64_t, std::set<size_t>> service_partitions;
        std::map<int64_t, int> service_counts;
        int total_rows = 0;
        for (size_t i = 0; i < 4; ++i) {
            auto p = hub->HubPartition(i);
            ASSERT_TRUE(p != nullptr);
            std::vector<int64_t> ids;
            std::vector<int64_t> service_ids;
            ASSERT_TRUE(DrainStreamInt64Columns(p.get(), &ids, &service_ids));
            ASSERT_EQ(ids.size(), service_ids.size());
            total_rows += static_cast<int>(ids.size());
            for (size_t k = 0; k < service_ids.size(); ++k) {
                service_partitions[service_ids[k]].insert(i);
                service_counts[service_ids[k]] += 1;
            }
        }
        ASSERT_EQ(total_rows, 4);
        ASSERT_EQ(service_counts.size(), size_t(2));
        for (const auto& kv : service_counts) {
            ASSERT_EQ(kv.second, 2);
            ASSERT_TRUE(service_partitions[kv.first].size() == 1);
        }
    }
    std::puts("[PASS] T38C");

    // T38D: 参数规则校验（仅 range_rows 且无 strategy -> 报错）
    {
        std::string rsp;
        const std::string seed_name = "dispatch_seed_" + suffix;
        ASSERT_EQ(
            exec("/scheduler/batch/execute",
                 MakeReq(
                     "SELECT * FROM dataframe." + seed_name +
                     " USING builtin.dataframe_dispatch_stream WITH range_rows=100 INTO stream_hub.dispatch_hub_auto_" +
                     suffix),
                 rsp),
            error::INTERNAL_ERROR);
        ASSERT_TRUE(rsp.find("DATAFRAME_DISPATCH_STRATEGY_REQUIRED") != std::string::npos);
    }
    std::puts("[PASS] T38D");

    // T39: 流式 execute/status/list + 数据流转
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        auto* stream_in = stream_factory->Get("ring", "in");
        auto* stream_out = stream_factory->Get("ring", "out");
        ASSERT_TRUE(stream_in != nullptr);
        ASSERT_TRUE(stream_out != nullptr);

        // 清理输出通道残留数据
        while (true) {
            PollEvent ev = stream_out->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        ASSERT_EQ(
            stream_exec("/scheduler/stream/execute",
                        MakeStreamReq("SELECT * FROM ring.in USING builtin.passthrough_stream INTO stream.out"), rsp),
            error::OK);
        const std::string task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!task_id.empty());

        ASSERT_EQ(stream_in->Put(MakeStreamBatch(1), 1001), 0);
        ASSERT_EQ(stream_in->Put(MakeStreamBatch(2), 1002), 0);
        ASSERT_EQ(stream_in->Put(MakeStreamBatch(3), 1003), 0);
        stream_in->CloseStream();

        std::string final_status;
        bool done = false;
        for (int i = 0; i < 300; ++i) {
            std::string s_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task_id), s_rsp), error::OK);
            final_status = ParseStatus(s_rsp);
            if (final_status == "stopped" || final_status == "cancelled" || final_status == "failed") {
                done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(done);
        ASSERT_EQ(final_status, "stopped");

        int rows = 0;
        for (int i = 0; i < 200 && rows < 3; ++i) {
            PollEvent ev = stream_out->PollNext(10);
            if (ev.kind == PollEventKind::kData && ev.batch.data) {
                rows += static_cast<int>(ev.batch.data->num_rows());
            }
        }
        ASSERT_EQ(rows, 3);

        std::string list_rsp;
        ASSERT_EQ(stream_list("/scheduler/stream/list", "{}", list_rsp), error::OK);
        ASSERT_TRUE(ListContainsTaskId(list_rsp, task_id));
    }
    std::puts("[PASS] T39");

    // T40: 流式 stop 终止运行中任务
    {
        std::string rsp;
        auto* stop_in = stream_factory->Get("ring", "stop_in");
        auto* stop_out = stream_factory->Get("ring", "stop_out");
        ASSERT_TRUE(stop_in != nullptr);
        ASSERT_TRUE(stop_out != nullptr);

        while (true) {
            PollEvent ev = stop_out->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        ASSERT_EQ(
            stream_exec(
                "/scheduler/stream/execute",
                MakeStreamReq("SELECT * FROM ring.stop_in USING builtin.passthrough_stream INTO stream.stop_out"), rsp),
            error::OK);
        const std::string task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!task_id.empty());

        bool seen_running = false;
        for (int i = 0; i < 100; ++i) {
            std::string s_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task_id), s_rsp), error::OK);
            const std::string st = ParseStatus(s_rsp);
            if (st == "running" || st == "stopping") {
                seen_running = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(seen_running);

        std::string stop_rsp;
        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq(task_id), stop_rsp), error::OK);
        const std::string stop_status = ParseStatus(stop_rsp);
        ASSERT_EQ(stop_status, "stopped");

        std::string status_rsp;
        ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task_id), status_rsp), error::OK);
        const std::string final_status = ParseStatus(status_rsp);
        ASSERT_EQ(final_status, "stopped");

        std::string list_rsp;
        ASSERT_EQ(stream_list("/scheduler/stream/list", "{}", list_rsp), error::OK);
        ASSERT_TRUE(ListContainsTaskId(list_rsp, task_id));
    }
    std::puts("[PASS] T40");

    // T41: 内置 tcp_session_mock 通道 + tcp_service_merge_stream 算子链路
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.tcp_service_merge_stream"})", rsp), error::OK);

        auto* tcp_src = stream_factory->Get("tcp_session_mock", "tcp_src");
        auto* svc_out = stream_factory->Get("ring", "svc_out");
        ASSERT_TRUE(tcp_src != nullptr);
        ASSERT_TRUE(svc_out != nullptr);

        while (true) {
            PollEvent ev = svc_out->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM tcp_session_mock.tcp_src "
                                            "USING builtin.tcp_service_merge_stream INTO stream.svc_out"),
                              rsp),
                  error::OK);
        const std::string task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!task_id.empty());

        std::string final_status;
        bool done = false;
        for (int i = 0; i < 300; ++i) {
            std::string s_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task_id), s_rsp), error::OK);
            final_status = ParseStatus(s_rsp);
            if (final_status == "stopped" || final_status == "cancelled" || final_status == "failed") {
                done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(done);
        ASSERT_EQ(final_status, "stopped");

        int out_rows = 0;
        bool schema_ok = false;
        for (int i = 0; i < 200; ++i) {
            PollEvent ev = svc_out->PollNext(20);
            if (ev.kind != PollEventKind::kData || !ev.batch.data) continue;
            out_rows += static_cast<int>(ev.batch.data->num_rows());
            auto schema = ev.batch.data->schema();
            ASSERT_TRUE(schema != nullptr);
            ASSERT_TRUE(schema->GetFieldIndex("clientIP") >= 0);
            ASSERT_TRUE(schema->GetFieldIndex("serverIP") >= 0);
            ASSERT_TRUE(schema->GetFieldIndex("serverPort") >= 0);
            ASSERT_TRUE(schema->GetFieldIndex("bps") >= 0);
            ASSERT_TRUE(schema->GetFieldIndex("pps") >= 0);
            ASSERT_TRUE(schema->GetFieldIndex("clientPort") < 0);
            schema_ok = true;
            if (out_rows > 0) break;
        }
        ASSERT_TRUE(schema_ok);
        ASSERT_TRUE(out_rows > 0);
    }
    std::puts("[PASS] T41");

    // T42: 非 stream sink 在并行写能力不足时直接失败（无隐式降级）
    {
        std::string rsp;
        ASSERT_EQ(op_registry->Register("custom.parallel_passthrough_stream",
                                        []() -> IOperator* { return new ParallelPassthroughStreamOperator(); }),
                  0);
        ASSERT_EQ(upsert_batch("/operators/upsert_batch", R"({
            "operators":[
                {
                    "category":"custom",
                    "name":"parallel_passthrough_stream",
                    "type":"cpp",
                    "source":"e2e",
                    "description":"e2e parallel passthrough stream",
                    "position":"DATA"
                }
            ]
        })",
                               rsp),
                  error::OK);
        ASSERT_EQ(activate("/operators/activate", R"({"name":"custom.parallel_passthrough_stream"})", rsp), error::OK);

        ASSERT_EQ(
            stream_exec("/scheduler/stream/execute",
                        MakeStreamReq("SELECT * FROM tcp_session_mock.tcp_src_stateless "
                                      "USING custom.parallel_passthrough_stream INTO dataframe.stream_single_writer"),
                        rsp),
            error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_SINK_CAPABILITY_MISMATCH") != std::string::npos);
    }
    std::puts("[PASS] T42");

    // T43: INTO 数据库目标规则（builtin 两段式报错；普通算子可接收两段式 DB 通道）
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);
        ASSERT_EQ(op_registry->Register("custom.db_direct_writer_stream",
                                        []() -> IOperator* { return new DbDirectWriterStreamOperator(); }),
                  0);
        ASSERT_EQ(upsert_batch("/operators/upsert_batch", R"({
            "operators":[
                {
                    "category":"custom",
                    "name":"db_direct_writer_stream",
                    "type":"cpp",
                    "source":"e2e",
                    "description":"e2e custom stream db writer",
                    "position":"DATA"
                }
            ]
        })",
                               rsp),
                  error::OK);
        ASSERT_EQ(activate("/operators/activate", R"({"name":"custom.db_direct_writer_stream"})", rsp), error::OK);

        auto wait_stream_terminal = [&](const std::string& task_id, std::string* final_status) -> bool {
            for (int i = 0; i < 400; ++i) {
                std::string s_rsp;
                if (stream_status("/scheduler/stream/status", MakeTaskReq(task_id), s_rsp) != error::OK) {
                    return false;
                }
                const std::string st = ParseStatus(s_rsp);
                if (st == "stopped" || st == "cancelled" || st == "failed") {
                    if (final_status) *final_status = st;
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        };

        // case 1: builtin + 三段式目标成功
        const int64_t src_rows_before = QueryCount(db, "SELECT * FROM src");
        ASSERT_EQ(src_rows_before, 3);
        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM tcp_session_mock.tcp_src "
                                            "USING builtin.passthrough_stream "
                                            "INTO sqlite.local.t44_into"),
                              rsp),
                  error::OK);
        std::string task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!task_id.empty());
        std::string terminal_status;
        ASSERT_TRUE(wait_stream_terminal(task_id, &terminal_status));
        ASSERT_EQ(terminal_status, "stopped");
        ASSERT_TRUE(QueryCount(db, "SELECT * FROM t44_into") > 0);
        ASSERT_EQ(QueryCount(db, "SELECT * FROM src"), src_rows_before);

        // case 2: WITH sink_table 不再作为框架兜底语义
        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM tcp_session_mock.tcp_src "
                                            "USING builtin.passthrough_stream WITH sink_table=t44_with "
                                            "INTO sqlite.local"),
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("sink_table") != std::string::npos);

        // case 3: builtin + 两段式 DB 目标失败（要求显式三段式）
        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM tcp_session_mock.tcp_src "
                                            "USING builtin.passthrough_stream INTO sqlite.local"),
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("requires explicit table") != std::string::npos);

        // case 4: 普通算子可接收两段式 DB 通道并自行写入
        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM tcp_session_mock.tcp_src "
                                            "USING custom.db_direct_writer_stream INTO sqlite.local"),
                              rsp),
                  error::OK);
        task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!task_id.empty());
        terminal_status.clear();
        ASSERT_TRUE(wait_stream_terminal(task_id, &terminal_status));
        ASSERT_EQ(terminal_status, "stopped");
        ASSERT_TRUE(QueryCount(db, "SELECT * FROM t44_two_segment_custom") > 0);
    }
    std::puts("[PASS] T43");

    // T44: Story 14.11 T5 回归（缺失注册/非法配置/重复创建）
    {
        std::string rsp;
        ASSERT_EQ(stream_add("/channels/stream/add",
                             R"({"type":"no_such_stream_type","name":"x_missing","options":{}})", rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("add stream channel failed") != std::string::npos ||
                    rsp.find("unsupported stream channel type") != std::string::npos);

        ASSERT_EQ(
            stream_add(
                "/channels/stream/add",
                R"({"type":"ring","name":"x_invalid","options":{"ring_mode":"spsc","ring_size":3,"overflow":"drop","finite":false}})",
                rsp),
            error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("add stream channel failed") != std::string::npos ||
                    rsp.find("invalid option") != std::string::npos);

        ASSERT_EQ(
            stream_add(
                "/channels/stream/add",
                R"({"type":"ring","name":"x_dup","options":{"ring_mode":"spsc","ring_size":256,"overflow":"drop","finite":false,"batch_rows":64}})",
                rsp),
            error::OK);
        ASSERT_EQ(
            stream_add(
                "/channels/stream/add",
                R"({"type":"ring","name":"x_dup","options":{"ring_mode":"spsc","ring_size":256,"overflow":"drop","finite":false,"batch_rows":64}})",
                rsp),
            error::CONFLICT);
    }
    std::puts("[PASS] T44");

    // T46: Story 14.12 回归（结构化 add/query + split/merge selector 语义）
    {
        std::string rsp;
        ASSERT_EQ(stream_add("/channels/stream/add", R"({
            "type":"stream_hub",
            "name":"npm_hub",
            "role":"both",
            "options":{
                "mode":"split",
                "partition_count":2,
                "partition_ring_mode":"spsc",
                "partition_ring_size":256
            }
        })",
                             rsp),
                  error::OK);

        ASSERT_EQ(stream_add("/channels/stream/add", R"({
            "type":"stream_hub",
            "name":"npm_merge",
            "role":"both",
            "options":{
                "mode":"merge",
                "partition_count":2,
                "partition_ring_mode":"spsc",
                "partition_ring_size":256
            }
        })",
                             rsp),
                  error::OK);

        ASSERT_EQ(stream_add("/channels/stream/add", R"({
            "type":"ring",
            "name":"source_only_ring",
            "role":"source",
            "options":{
                "ring_mode":"spsc",
                "ring_size":256,
                "overflow":"drop",
                "finite":false
            }
        })",
                             rsp),
                  error::OK);

        ASSERT_EQ(stream_add("/channels/stream/add", R"({
            "type":"ring",
            "name":"sink_only_ring",
            "role":"sink",
            "options":{
                "ring_mode":"spsc",
                "ring_size":256,
                "overflow":"drop",
                "finite":false
            }
        })",
                             rsp),
                  error::OK);

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM tcp_session_mock.tcp_src "
                                            "USING builtin.passthrough_stream INTO stream.source_only_ring"),
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_CHANNEL_ROLE_MISMATCH") != std::string::npos);

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM stream.sink_only_ring "
                                            "USING builtin.passthrough_stream INTO dataframe.sink_role_bad"),
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_CHANNEL_ROLE_MISMATCH") != std::string::npos);

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM tcp_session_mock.tcp_src "
                                            "USING builtin.passthrough_stream INTO stream.npm_hub[0]"),
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_HUB_SELECTOR_NOT_ALLOWED_INTO") != std::string::npos);

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM stream.npm_merge[*] "
                                            "USING builtin.passthrough_stream INTO dataframe.npm_merge_bad"),
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_HUB_SELECTOR_NOT_ALLOWED_MERGE") != std::string::npos);

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM tcp_session_mock.tcp_src "
                                            "USING builtin.passthrough_stream INTO stream.npm_hub"),
                              rsp),
                  error::OK);
        std::string producer_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!producer_task_id.empty());

        auto wait_stream_terminal = [&](const std::string& task_id, std::string* final_status) -> bool {
            for (int i = 0; i < 500; ++i) {
                std::string s_rsp;
                if (stream_status("/scheduler/stream/status", MakeTaskReq(task_id), s_rsp) != error::OK) {
                    return false;
                }
                const std::string st = ParseStatus(s_rsp);
                if (st == "stopped" || st == "cancelled" || st == "failed") {
                    if (final_status) *final_status = st;
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        };

        std::string terminal_status;
        ASSERT_TRUE(wait_stream_terminal(producer_task_id, &terminal_status));
        ASSERT_EQ(terminal_status, "stopped");

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              MakeStreamReq("SELECT * FROM stream.npm_hub "
                                            "USING builtin.passthrough_stream INTO dataframe.npm_auto"),
                              rsp),
                  error::OK);

        rapidjson::Document exec_doc;
        exec_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!exec_doc.HasParseError() && exec_doc.IsObject());
        ASSERT_TRUE(exec_doc.HasMember("resolved_sources") && exec_doc["resolved_sources"].IsArray());
        ASSERT_EQ(exec_doc["resolved_sources"].Size(), 2u);
        ASSERT_TRUE(exec_doc.HasMember("source_expand_rule") && exec_doc["source_expand_rule"].IsString());
        ASSERT_EQ(std::string(exec_doc["source_expand_rule"].GetString()), "auto_wildcard");

        std::string consumer_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!consumer_task_id.empty());
        std::string status_rsp;
        ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(consumer_task_id), status_rsp), error::OK);
        rapidjson::Document status_doc;
        status_doc.Parse(status_rsp.c_str());
        ASSERT_TRUE(!status_doc.HasParseError() && status_doc.IsObject());
        ASSERT_TRUE(status_doc.HasMember("resolved_sources") && status_doc["resolved_sources"].IsArray());
        ASSERT_EQ(status_doc["resolved_sources"].Size(), 2u);
        ASSERT_TRUE(status_doc.HasMember("source_expand_rule") && status_doc["source_expand_rule"].IsString());
        ASSERT_EQ(std::string(status_doc["source_expand_rule"].GetString()), "auto_wildcard");

        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq(consumer_task_id), status_rsp), error::OK);
        status_doc.Parse(status_rsp.c_str());
        ASSERT_TRUE(!status_doc.HasParseError() && status_doc.IsObject());
        ASSERT_TRUE(status_doc.HasMember("resolved_sources") && status_doc["resolved_sources"].IsArray());
        ASSERT_EQ(status_doc["resolved_sources"].Size(), 2u);

        std::string query_rsp;
        auto stream_query = FindRouteHandler(loader, "POST", "/channels/stream/query");
        ASSERT_TRUE(stream_query != nullptr);
        ASSERT_EQ(stream_query("/channels/stream/query", "{}", query_rsp), error::OK);
        rapidjson::Document qdoc;
        qdoc.Parse(query_rsp.c_str());
        ASSERT_TRUE(!qdoc.HasParseError() && qdoc.IsObject());
        ASSERT_TRUE(qdoc.HasMember("channels") && qdoc["channels"].IsArray());
        bool found_split_hub = false;
        bool found_merge_hub = false;
        for (const auto& item : qdoc["channels"].GetArray()) {
            if (!item.IsObject()) continue;
            if (!item.HasMember("name") || !item["name"].IsString()) continue;
            const std::string name = item["name"].GetString();
            if (name == "npm_hub") {
                found_split_hub = true;
                ASSERT_TRUE(item.HasMember("role") && item["role"].IsString());
                ASSERT_EQ(std::string(item["role"].GetString()), "both");
                ASSERT_TRUE(item.HasMember("option_json") && item["option_json"].IsObject());
                ASSERT_TRUE(item.HasMember("derived_channels") && item["derived_channels"].IsArray());
                ASSERT_EQ(item["derived_channels"].Size(), 2u);
            }
            if (name == "npm_merge") {
                found_merge_hub = true;
                ASSERT_TRUE(item.HasMember("derived_channels") && item["derived_channels"].IsArray());
                ASSERT_EQ(item["derived_channels"].Size(), 0u);
            }
        }
        ASSERT_TRUE(found_split_hub);
        ASSERT_TRUE(found_merge_hub);
    }
    std::puts("[PASS] T46");

    // T46b: Stream 通道重置（同配置重建，清理 cancel 状态）
    {
        std::string rsp;
        const std::string reset_name = "reset_ring_" + suffix;
        rapidjson::StringBuffer add_buf;
        rapidjson::Writer<rapidjson::StringBuffer> add_w(add_buf);
        add_w.StartObject();
        add_w.Key("type");
        add_w.String("ring");
        add_w.Key("name");
        add_w.String(reset_name.c_str());
        add_w.Key("role");
        add_w.String("both");
        add_w.Key("options");
        add_w.StartObject();
        add_w.Key("ring_mode");
        add_w.String("spsc");
        add_w.Key("ring_size");
        add_w.Int(256);
        add_w.Key("overflow");
        add_w.String("drop");
        add_w.Key("finite");
        add_w.Bool(false);
        add_w.EndObject();
        add_w.EndObject();

        ASSERT_EQ(stream_add("/channels/stream/add", add_buf.GetString(), rsp), error::OK);
        auto* reset_ch = dynamic_cast<IStreamChannel*>(stream_factory->Get("ring", reset_name.c_str()));
        ASSERT_TRUE(reset_ch != nullptr);
        reset_ch->Cancel();
        ASSERT_EQ(reset_ch->Put(MakeStreamBatch(7001), 0), ECANCELED);

        rapidjson::StringBuffer reset_buf;
        rapidjson::Writer<rapidjson::StringBuffer> reset_w(reset_buf);
        reset_w.StartObject();
        reset_w.Key("type");
        reset_w.String("ring");
        reset_w.Key("name");
        reset_w.String(reset_name.c_str());
        reset_w.EndObject();
        ASSERT_EQ(stream_reset("/channels/stream/reset", reset_buf.GetString(), rsp), error::OK);

        auto* reset_ch_after = dynamic_cast<IStreamChannel*>(stream_factory->Get("ring", reset_name.c_str()));
        ASSERT_TRUE(reset_ch_after != nullptr);
        ASSERT_EQ(reset_ch_after->Put(MakeStreamBatch(7002), 0), 0);
    }
    std::puts("[PASS] T46b");

    // T46c: Stream 通道重置冲突与不存在校验
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string busy_name = "reset_busy_" + suffix;
        rapidjson::StringBuffer add_buf;
        rapidjson::Writer<rapidjson::StringBuffer> add_w(add_buf);
        add_w.StartObject();
        add_w.Key("type");
        add_w.String("ring");
        add_w.Key("name");
        add_w.String(busy_name.c_str());
        add_w.Key("role");
        add_w.String("both");
        add_w.Key("options");
        add_w.StartObject();
        add_w.Key("ring_mode");
        add_w.String("spsc");
        add_w.Key("ring_size");
        add_w.Int(256);
        add_w.Key("overflow");
        add_w.String("drop");
        add_w.Key("finite");
        add_w.Bool(false);
        add_w.EndObject();
        add_w.EndObject();
        ASSERT_EQ(stream_add("/channels/stream/add", add_buf.GetString(), rsp), error::OK);

        rapidjson::StringBuffer exec_buf;
        rapidjson::Writer<rapidjson::StringBuffer> exec_w(exec_buf);
        exec_w.StartObject();
        exec_w.Key("sql_text");
        exec_w.String(
            ("SELECT * FROM ring." + busy_name + " USING builtin.passthrough_stream INTO dataframe.reset_busy_out")
                .c_str());
        exec_w.EndObject();
        ASSERT_EQ(stream_exec("/scheduler/stream/execute", exec_buf.GetString(), rsp), error::OK);
        const std::string busy_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!busy_task_id.empty());

        rapidjson::StringBuffer reset_busy_buf;
        rapidjson::Writer<rapidjson::StringBuffer> reset_busy_w(reset_busy_buf);
        reset_busy_w.StartObject();
        reset_busy_w.Key("type");
        reset_busy_w.String("ring");
        reset_busy_w.Key("name");
        reset_busy_w.String(busy_name.c_str());
        reset_busy_w.EndObject();
        ASSERT_EQ(stream_reset("/channels/stream/reset", reset_busy_buf.GetString(), rsp), error::CONFLICT);

        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq(busy_task_id), rsp), error::OK);

        ASSERT_EQ(stream_reset("/channels/stream/reset", R"({"type":"ring","name":"reset_not_exists"})", rsp),
                  error::NOT_FOUND);
    }
    std::puts("[PASS] T46c");

    // T47: Web 代理流式通道查询接口（严格语义：上游不可达时返回 UNAVAILABLE）
    {
        const std::filesystem::path web_db_path =
            std::filesystem::temp_directory_path() / ("flowsql_s9_3_web_" + suffix + ".db");
        std::filesystem::remove(web_db_path);

        // 当前 e2e 用例未加载 Gateway/Router 网络服务，Web 代理请求应返回 UNAVAILABLE。
        std::string web_opt = "host=127.0.0.1;port=18081;db_path=" + web_db_path.string() + ";gateway=127.0.0.1:59883";
        const char* web_libs[] = {"libflowsql_web.so"};
        const char* web_opts[] = {web_opt.c_str()};
        ASSERT_EQ(loader->Load(get_absolute_process_path(), web_libs, web_opts, 1), 0);

        fnRouterHandler web_stream_query = nullptr;
        fnRouterHandler web_stream_definitions_query = nullptr;
        fnRouterHandler web_stream_reset = nullptr;
        web_stream_query = FindRouteHandler(loader, "POST", "/api/channels/stream/query");
        web_stream_definitions_query = FindRouteHandler(loader, "POST", "/api/channels/stream/definitions/query");
        web_stream_reset = FindRouteHandler(loader, "POST", "/api/channels/stream/reset");
        ASSERT_TRUE(web_stream_query != nullptr);
        ASSERT_TRUE(web_stream_definitions_query != nullptr);
        ASSERT_TRUE(web_stream_reset != nullptr);

        std::string rsp;
        ASSERT_EQ(web_stream_query("/api/channels/stream/query", "{}", rsp), error::UNAVAILABLE);
        ASSERT_TRUE(rsp.find("service unreachable") != std::string::npos);
        ASSERT_EQ(web_stream_definitions_query("/api/channels/stream/definitions/query", "{}", rsp),
                  error::UNAVAILABLE);
        ASSERT_TRUE(rsp.find("service unreachable") != std::string::npos);
        ASSERT_EQ(web_stream_reset("/api/channels/stream/reset", R"({"type":"ring","name":"x"})", rsp),
                  error::UNAVAILABLE);
        ASSERT_TRUE(rsp.find("service unreachable") != std::string::npos);
        std::filesystem::remove(web_db_path);
    }
    std::puts("[PASS] T47");

    // T48: Stream Group DAG（线性两节点）执行/状态/列表
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string group_src_name = "group_src_" + suffix;
        const std::string group_mid_name = "group_mid_" + suffix;
        const std::string group_out_name = "group_out_" + suffix;

        auto make_add_ring_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(256);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(group_src_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(group_mid_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(group_out_name), rsp), error::OK);

        auto* group_src = stream_factory->Get("ring", group_src_name.c_str());
        auto* group_out = stream_factory->Get("ring", group_out_name.c_str());
        ASSERT_TRUE(group_src != nullptr);
        ASSERT_TRUE(group_out != nullptr);

        while (true) {
            PollEvent ev = group_out->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        const std::string sql1 =
            "SELECT * FROM ring." + group_src_name + " USING builtin.passthrough_stream INTO stream." + group_mid_name;
        const std::string sql2 = "SELECT * FROM stream." + group_mid_name +
                                 " USING builtin.passthrough_stream INTO stream." + group_out_name;

        const std::string group_sql_text = sql1 + ";\n" + sql2 + ";";

        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("sql_text");
        w.String(group_sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::OK);
        rapidjson::Document submit_doc;
        submit_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!submit_doc.HasParseError() && submit_doc.IsObject());
        ASSERT_TRUE(submit_doc.HasMember("runtime_kind") && submit_doc["runtime_kind"].IsString());
        ASSERT_EQ(std::string(submit_doc["runtime_kind"].GetString()), "group");
        ASSERT_TRUE(submit_doc.HasMember("node_count") && submit_doc["node_count"].IsUint());
        ASSERT_EQ(submit_doc["node_count"].GetUint(), 2u);
        const std::string group_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!group_task_id.empty());

        ASSERT_EQ(group_src->Put(MakeStreamBatch(11), 2001), 0);
        ASSERT_EQ(group_src->Put(MakeStreamBatch(12), 2002), 0);
        ASSERT_EQ(group_src->Put(MakeStreamBatch(13), 2003), 0);
        group_src->CloseStream();

        bool group_running_seen = false;
        for (int i = 0; i < 300; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(group_task_id), status_rsp), error::OK);
            rapidjson::Document status_doc;
            status_doc.Parse(status_rsp.c_str());
            ASSERT_TRUE(!status_doc.HasParseError() && status_doc.IsObject());
            ASSERT_TRUE(status_doc.HasMember("runtime_kind") && status_doc["runtime_kind"].IsString());
            ASSERT_EQ(std::string(status_doc["runtime_kind"].GetString()), "group");
            ASSERT_TRUE(status_doc.HasMember("nodes") && status_doc["nodes"].IsArray());
            ASSERT_EQ(status_doc["nodes"].Size(), 2u);
            ASSERT_TRUE(status_doc.HasMember("resolved_sources") && status_doc["resolved_sources"].IsArray());
            ASSERT_EQ(status_doc["resolved_sources"].Size(), 2u);
            bool found_n1_sources = false;
            bool found_n2_sources = false;
            for (const auto& rs : status_doc["resolved_sources"].GetArray()) {
                ASSERT_TRUE(rs.IsObject());
                ASSERT_TRUE(rs.HasMember("node_id") && rs["node_id"].IsString());
                ASSERT_TRUE(rs.HasMember("sources") && rs["sources"].IsArray());
                const std::string node_id = rs["node_id"].GetString();
                if (node_id == "n1") {
                    found_n1_sources = true;
                    ASSERT_TRUE(rs["sources"].Size() >= 1u);
                } else if (node_id == "n2") {
                    found_n2_sources = true;
                    ASSERT_TRUE(rs["sources"].Size() >= 1u);
                }
            }
            ASSERT_TRUE(found_n1_sources);
            ASSERT_TRUE(found_n2_sources);
            const std::string st = ParseStatus(status_rsp);
            if (st == "running" || st == "preparing" || st == "stopping") {
                group_running_seen = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(group_running_seen);

        int out_rows = 0;
        for (int i = 0; i < 300 && out_rows < 3; ++i) {
            PollEvent ev = group_out->PollNext(10);
            if (ev.kind == PollEventKind::kData && ev.batch.data) {
                out_rows += static_cast<int>(ev.batch.data->num_rows());
            }
        }
        ASSERT_EQ(out_rows, 3);

        std::string stop_rsp;
        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq(group_task_id), stop_rsp), error::OK);
        ASSERT_EQ(ParseStatus(stop_rsp), "stopped");
        rapidjson::Document stop_doc;
        stop_doc.Parse(stop_rsp.c_str());
        ASSERT_TRUE(!stop_doc.HasParseError() && stop_doc.IsObject());
        ASSERT_TRUE(stop_doc.HasMember("resolved_sources") && stop_doc["resolved_sources"].IsArray());
        ASSERT_EQ(stop_doc["resolved_sources"].Size(), 2u);

        std::string list_rsp;
        ASSERT_EQ(stream_list("/scheduler/stream/list", "{}", list_rsp), error::OK);
        ASSERT_TRUE(ListContainsTaskId(list_rsp, group_task_id));
    }
    std::puts("[PASS] T48");

    // T49: Stream Group DAG source_share_sets 同源广播（单读多分支）
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string src_name = "share_src_" + suffix;
        const std::string out1_name = "share_out1_" + suffix;
        const std::string out2_name = "share_out2_" + suffix;

        auto make_add_ring_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(256);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out1_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out2_name), rsp), error::OK);

        auto* src = stream_factory->Get("ring", src_name.c_str());
        auto* out1 = stream_factory->Get("ring", out1_name.c_str());
        auto* out2 = stream_factory->Get("ring", out2_name.c_str());
        ASSERT_TRUE(src != nullptr);
        ASSERT_TRUE(out1 != nullptr);
        ASSERT_TRUE(out2 != nullptr);

        while (true) {
            PollEvent ev = out1->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }
        while (true) {
            PollEvent ev = out2->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        const std::string sql1 =
            "SELECT * FROM ring." + src_name + " USING builtin.passthrough_stream INTO stream." + out1_name;
        const std::string sql2 =
            "SELECT * FROM ring." + src_name + " USING builtin.passthrough_stream INTO stream." + out2_name;

        const std::string group_sql_text = sql1 + ";\n" + sql2 + ";";

        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("sql_text");
        w.String(group_sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::OK);
        rapidjson::Document submit_doc;
        submit_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!submit_doc.HasParseError() && submit_doc.IsObject());
        ASSERT_TRUE(submit_doc.HasMember("runtime_kind") && submit_doc["runtime_kind"].IsString());
        ASSERT_EQ(std::string(submit_doc["runtime_kind"].GetString()), "group");
        ASSERT_TRUE(submit_doc.HasMember("share_set_count") && submit_doc["share_set_count"].IsUint());
        ASSERT_EQ(submit_doc["share_set_count"].GetUint(), 1u);
        const std::string group_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!group_task_id.empty());

        ASSERT_EQ(src->Put(MakeStreamBatch(21), 3001), 0);
        ASSERT_EQ(src->Put(MakeStreamBatch(22), 3002), 0);
        ASSERT_EQ(src->Put(MakeStreamBatch(23), 3003), 0);
        src->CloseStream();

        bool group_done = false;
        for (int i = 0; i < 800; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(group_task_id), status_rsp), error::OK);
            rapidjson::Document status_doc;
            status_doc.Parse(status_rsp.c_str());
            ASSERT_TRUE(!status_doc.HasParseError() && status_doc.IsObject());
            ASSERT_TRUE(status_doc.HasMember("share_sets") && status_doc["share_sets"].IsArray());
            ASSERT_TRUE(!status_doc["share_sets"].Empty());
            ASSERT_TRUE(status_doc.HasMember("resolved_sources") && status_doc["resolved_sources"].IsArray());
            ASSERT_EQ(status_doc["resolved_sources"].Size(), 2u);
            for (const auto& rs : status_doc["resolved_sources"].GetArray()) {
                ASSERT_TRUE(rs.IsObject());
                ASSERT_TRUE(rs.HasMember("sources") && rs["sources"].IsArray());
                ASSERT_TRUE(rs["sources"].Size() >= 1u);
            }
            const std::string st = ParseStatus(status_rsp);
            if (st == "stopped" || st == "failed" || st == "cancelled") {
                ASSERT_EQ(st, "stopped");
                group_done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(group_done);

        int rows1 = 0;
        int rows2 = 0;
        for (int i = 0; i < 300 && (rows1 < 3 || rows2 < 3); ++i) {
            PollEvent ev1 = out1->PollNext(10);
            if (ev1.kind == PollEventKind::kData && ev1.batch.data) {
                rows1 += static_cast<int>(ev1.batch.data->num_rows());
            }
            PollEvent ev2 = out2->PollNext(10);
            if (ev2.kind == PollEventKind::kData && ev2.batch.data) {
                rows2 += static_cast<int>(ev2.batch.data->num_rows());
            }
        }
        ASSERT_EQ(rows1, 3);
        ASSERT_EQ(rows2, 3);
    }
    std::puts("[PASS] T49");

    // T49.1: source_share_set 高压下 coordinated drop 指标一致性
    {
        std::string rsp;
        ASSERT_EQ(op_registry->Register("custom.slow_passthrough_stream_late",
                                        []() -> IOperator* { return new SlowPassthroughStreamOperator(); }),
                  0);
        ASSERT_EQ(upsert_batch("/operators/upsert_batch", R"({
            "operators":[
                {
                    "category":"custom",
                    "name":"slow_passthrough_stream_late",
                    "type":"cpp",
                    "source":"e2e",
                    "description":"e2e slow passthrough stream",
                    "position":"DATA"
                }
            ]
        })",
                               rsp),
                  error::OK);
        ASSERT_EQ(activate("/operators/activate", R"({"name":"custom.slow_passthrough_stream_late"})", rsp), error::OK);
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string src_name = "share_pressure_src_" + suffix;
        const std::string out_fast_name = "share_pressure_fast_" + suffix;
        const std::string out_slow_name = "share_pressure_slow_" + suffix;

        auto make_add_ring_req = [](const std::string& name, int ring_size) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(ring_size);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src_name, 16384), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out_fast_name, 16384), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out_slow_name, 16384), rsp), error::OK);

        auto* src = stream_factory->Get("ring", src_name.c_str());
        auto* out_fast = stream_factory->Get("ring", out_fast_name.c_str());
        auto* out_slow = stream_factory->Get("ring", out_slow_name.c_str());
        ASSERT_TRUE(src != nullptr);
        ASSERT_TRUE(out_fast != nullptr);
        ASSERT_TRUE(out_slow != nullptr);

        while (true) {
            PollEvent ev = out_fast->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }
        while (true) {
            PollEvent ev = out_slow->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        const std::string sql_fast =
            "SELECT * FROM ring." + src_name + " USING builtin.passthrough_stream INTO stream." + out_fast_name;
        const std::string sql_slow = "SELECT * FROM ring." + src_name +
                                     " USING custom.slow_passthrough_stream_late INTO stream." + out_slow_name;
        const std::string group_sql_text = sql_fast + ";\n" + sql_slow + ";";

        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("timeout_s");
        w.Int(40);
        w.Key("sql_text");
        w.String(group_sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::OK);
        const std::string group_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!group_task_id.empty());

        constexpr int kInputBatches = 2600;
        int accepted_batches = 0;
        for (int i = 0; i < kInputBatches; ++i) {
            if (src->Put(MakeStreamBatch(100000 + i), 7000 + i) == 0) {
                ++accepted_batches;
            }
        }
        src->CloseStream();
        ASSERT_TRUE(accepted_batches > 0);

        bool done = false;
        std::string final_rsp;
        for (int i = 0; i < 1800; ++i) {
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(group_task_id), final_rsp), error::OK);
            const std::string st = ParseStatus(final_rsp);
            if (st == "stopped" || st == "failed" || st == "cancelled") {
                ASSERT_EQ(st, "stopped");
                done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(done);

        rapidjson::Document final_doc;
        final_doc.Parse(final_rsp.c_str());
        ASSERT_TRUE(!final_doc.HasParseError() && final_doc.IsObject());
        ASSERT_TRUE(final_doc.HasMember("share_sets") && final_doc["share_sets"].IsArray());
        ASSERT_EQ(final_doc["share_sets"].Size(), 1u);
        const auto& ss = final_doc["share_sets"][0];
        ASSERT_TRUE(ss.IsObject());
        ASSERT_TRUE(ss.HasMember("input_batches") && ss["input_batches"].IsUint64());
        ASSERT_TRUE(ss.HasMember("delivered_batches") && ss["delivered_batches"].IsUint64());
        ASSERT_TRUE(ss.HasMember("dropped_batches_shared") && ss["dropped_batches_shared"].IsUint64());
        ASSERT_TRUE(ss.HasMember("input_rows") && ss["input_rows"].IsUint64());
        ASSERT_TRUE(ss.HasMember("delivered_rows") && ss["delivered_rows"].IsUint64());
        ASSERT_TRUE(ss.HasMember("dropped_rows_shared") && ss["dropped_rows_shared"].IsUint64());
        ASSERT_TRUE(ss.HasMember("last_delivered_seq") && ss["last_delivered_seq"].IsUint64());
        ASSERT_TRUE(ss.HasMember("last_dropped_seq") && ss["last_dropped_seq"].IsUint64());

        const uint64_t input_batches = ss["input_batches"].GetUint64();
        const uint64_t delivered_batches = ss["delivered_batches"].GetUint64();
        const uint64_t dropped_batches = ss["dropped_batches_shared"].GetUint64();
        const uint64_t input_rows = ss["input_rows"].GetUint64();
        const uint64_t delivered_rows = ss["delivered_rows"].GetUint64();
        const uint64_t dropped_rows = ss["dropped_rows_shared"].GetUint64();
        const uint64_t last_delivered_seq = ss["last_delivered_seq"].GetUint64();
        const uint64_t last_dropped_seq = ss["last_dropped_seq"].GetUint64();

        ASSERT_EQ(input_batches, delivered_batches + dropped_batches);
        ASSERT_EQ(input_rows, delivered_rows + dropped_rows);
        ASSERT_TRUE(input_batches > 0);
        ASSERT_TRUE(dropped_batches > 0);
        ASSERT_TRUE(last_delivered_seq <= input_batches);
        ASSERT_TRUE(last_dropped_seq > 0 && last_dropped_seq <= input_batches);

        ASSERT_TRUE(final_doc.HasMember("nodes") && final_doc["nodes"].IsArray());
        ASSERT_EQ(final_doc["nodes"].Size(), 2u);
        uint64_t node1_processed_rows = 0;
        uint64_t node2_processed_rows = 0;
        uint64_t node1_output_rows = 0;
        uint64_t node2_output_rows = 0;
        bool found_n1 = false;
        bool found_n2 = false;
        for (const auto& node : final_doc["nodes"].GetArray()) {
            ASSERT_TRUE(node.IsObject());
            ASSERT_TRUE(node.HasMember("id") && node["id"].IsString());
            ASSERT_TRUE(node.HasMember("processed_rows") && node["processed_rows"].IsUint64());
            ASSERT_TRUE(node.HasMember("output_rows") && node["output_rows"].IsUint64());
            const std::string node_id = node["id"].GetString();
            if (node_id == "n1") {
                found_n1 = true;
                node1_processed_rows = node["processed_rows"].GetUint64();
                node1_output_rows = node["output_rows"].GetUint64();
            } else if (node_id == "n2") {
                found_n2 = true;
                node2_processed_rows = node["processed_rows"].GetUint64();
                node2_output_rows = node["output_rows"].GetUint64();
            }
        }
        ASSERT_TRUE(found_n1);
        ASSERT_TRUE(found_n2);
        ASSERT_EQ(node1_processed_rows, node2_processed_rows);
        ASSERT_EQ(node1_output_rows, node2_output_rows);
        ASSERT_EQ(node1_processed_rows, delivered_rows);
        ASSERT_EQ(node2_processed_rows, delivered_rows);
    }
    std::puts("[PASS] T49.1");

    // T50: Group 共享 stream sink 并发写能力校验（SPSC 拒绝，MPSC 允许）
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string src1_name = "sink_cap_src1_" + suffix;
        const std::string src2_name = "sink_cap_src2_" + suffix;
        const std::string spsc_sink_name = "sink_cap_spsc_" + suffix;
        const std::string mpsc_sink_name = "sink_cap_mpsc_" + suffix;

        auto make_add_ring_req = [](const std::string& name, const char* mode) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String(mode);
            w.Key("ring_size");
            w.Int(256);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src1_name, "spsc"), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src2_name, "spsc"), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(spsc_sink_name, "spsc"), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(mpsc_sink_name, "mpsc"), rsp), error::OK);

        const std::string sql1 =
            "SELECT * FROM ring." + src1_name + " USING builtin.passthrough_stream INTO stream." + spsc_sink_name;
        const std::string sql2 =
            "SELECT * FROM ring." + src2_name + " USING builtin.passthrough_stream INTO stream." + spsc_sink_name;

        const std::string invalid_sql_text = sql1 + ";\n" + sql2 + ";";
        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("sql_text");
        w.String(invalid_sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_GROUP_SINK_CAPABILITY_MISMATCH") != std::string::npos);
        rapidjson::Document invalid_doc;
        invalid_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!invalid_doc.HasParseError() && invalid_doc.IsObject());
        ASSERT_TRUE(invalid_doc.HasMember("sink_key") && invalid_doc["sink_key"].IsString());
        ASSERT_TRUE(invalid_doc.HasMember("required") && invalid_doc["required"].IsObject());
        ASSERT_TRUE(invalid_doc["required"].HasMember("writers") && invalid_doc["required"]["writers"].IsUint());
        ASSERT_EQ(invalid_doc["required"]["writers"].GetUint(), 2u);
        ASSERT_TRUE(invalid_doc.HasMember("actual") && invalid_doc["actual"].IsObject());
        ASSERT_TRUE(invalid_doc["actual"].HasMember("put_mode") && invalid_doc["actual"]["put_mode"].IsString());
        ASSERT_EQ(std::string(invalid_doc["actual"]["put_mode"].GetString()), "SINGLE");

        const std::string sql3 =
            "SELECT * FROM ring." + src1_name + " USING builtin.passthrough_stream INTO stream." + mpsc_sink_name;
        const std::string sql4 =
            "SELECT * FROM ring." + src2_name + " USING builtin.passthrough_stream INTO stream." + mpsc_sink_name;

        const std::string valid_sql_text = sql3 + ";\n" + sql4 + ";";
        rapidjson::StringBuffer req_ok_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w_ok(req_ok_buf);
        w_ok.StartObject();
        w_ok.Key("execution_kind");
        w_ok.String("group");
        w_ok.Key("group_mode");
        w_ok.String("dag");
        w_ok.Key("sql_text");
        w_ok.String(valid_sql_text.c_str());
        w_ok.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_ok_buf.GetString(), rsp), error::OK);
        const std::string task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!task_id.empty());

        auto* src1 = stream_factory->Get("ring", src1_name.c_str());
        auto* src2 = stream_factory->Get("ring", src2_name.c_str());
        auto* sink = stream_factory->Get("ring", mpsc_sink_name.c_str());
        ASSERT_TRUE(src1 != nullptr);
        ASSERT_TRUE(src2 != nullptr);
        ASSERT_TRUE(sink != nullptr);

        while (true) {
            PollEvent ev = sink->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        ASSERT_EQ(src1->Put(MakeStreamBatch(31), 4001), 0);
        ASSERT_EQ(src2->Put(MakeStreamBatch(32), 4002), 0);
        src1->CloseStream();
        src2->CloseStream();

        bool done = false;
        for (int i = 0; i < 600; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task_id), status_rsp), error::OK);
            const std::string st = ParseStatus(status_rsp);
            if (st == "stopped" || st == "failed" || st == "cancelled") {
                ASSERT_EQ(st, "stopped");
                done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(done);

        int rows = 0;
        for (int i = 0; i < 200 && rows < 2; ++i) {
            PollEvent ev = sink->PollNext(10);
            if (ev.kind == PollEventKind::kData && ev.batch.data) {
                rows += static_cast<int>(ev.batch.data->num_rows());
            }
        }
        ASSERT_EQ(rows, 2);
    }
    std::puts("[PASS] T50");

    // T50.1: 非 stream sink 并发写限制（同一 dataframe sink 多 writer 拒绝）
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string src1_name = "nssw_src1_" + suffix;
        const std::string src2_name = "nssw_src2_" + suffix;
        const std::string sink_df_name = "nssw_sink_" + suffix;

        auto make_add_ring_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(256);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src1_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src2_name), rsp), error::OK);

        const std::string sql1 =
            "SELECT * FROM ring." + src1_name + " USING builtin.passthrough_stream INTO dataframe." + sink_df_name;
        const std::string sql2 =
            "SELECT * FROM ring." + src2_name + " USING builtin.passthrough_stream INTO dataframe." + sink_df_name;
        const std::string sql_text = sql1 + ";\n" + sql2 + ";";

        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("sql_text");
        w.String(sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_GROUP_NON_STREAM_SINK_MULTI_WRITER") != std::string::npos);
    }
    std::puts("[PASS] T50.1");

    // T51: Group timeout 返回语义错误码 STREAM_GROUP_TIMEOUT
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string timeout_src_name = "timeout_src_" + suffix;
        const std::string timeout_mid_name = "timeout_mid_" + suffix;
        const std::string timeout_out_name = "timeout_out_" + suffix;

        auto make_add_ring_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(256);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(timeout_src_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(timeout_mid_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(timeout_out_name), rsp), error::OK);
        auto* timeout_src = stream_factory->Get("ring", timeout_src_name.c_str());
        ASSERT_TRUE(timeout_src != nullptr);

        const std::string sql1 = "SELECT * FROM ring." + timeout_src_name +
                                 " USING builtin.passthrough_stream INTO stream." + timeout_mid_name;
        const std::string sql2 = "SELECT * FROM stream." + timeout_mid_name +
                                 " USING builtin.passthrough_stream INTO stream." + timeout_out_name;
        const std::string group_sql_text = sql1 + ";\n" + sql2 + ";";

        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("timeout_s");
        w.Int(1);
        w.Key("sql_text");
        w.String(group_sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::OK);
        const std::string task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!task_id.empty());
        ASSERT_EQ(timeout_src->Put(MakeStreamBatch(99), 5001), 0);

        bool done = false;
        std::string final_status;
        std::string final_rsp;
        for (int i = 0; i < 600; ++i) {
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task_id), final_rsp), error::OK);
            final_status = ParseStatus(final_rsp);
            if (final_status == "failed" || final_status == "stopped" || final_status == "cancelled") {
                done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(done);
        ASSERT_EQ(final_status, "failed");

        rapidjson::Document final_doc;
        final_doc.Parse(final_rsp.c_str());
        ASSERT_TRUE(!final_doc.HasParseError() && final_doc.IsObject());
        ASSERT_TRUE(final_doc.HasMember("error_code") && final_doc["error_code"].IsString());
        ASSERT_EQ(std::string(final_doc["error_code"].GetString()), "STREAM_GROUP_TIMEOUT");
        ASSERT_TRUE(final_doc.HasMember("error_message") && final_doc["error_message"].IsString());
        ASSERT_TRUE(std::string(final_doc["error_message"].GetString()).find("unfinished_nodes=") != std::string::npos);
    }
    std::puts("[PASS] T51");

    // T52: Scheduler stream execute 契约护栏（拒绝 legacy/dag 冲突输入）
    {
        std::string rsp;

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              R"({
                                  "execution_kind":"group",
                                  "group_mode":"dag",
                                  "sql_text":"SELECT * FROM ring.a USING builtin.passthrough_stream INTO stream.b;SELECT * FROM stream.b USING builtin.passthrough_stream INTO stream.c;",
                                  "dag":{"nodes":[]}
                              })",
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_GROUP_SQL_TEXT_INVALID") != std::string::npos);

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              R"({
                                  "execution_kind":"group",
                                  "group_mode":"dag",
                                  "sql_text":"SELECT * FROM ring.a USING builtin.passthrough_stream INTO stream.b;"
                              })",
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_GROUP_SQL_TEXT_INVALID") != std::string::npos);

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              R"({
                                  "execution_kind":"single",
                                  "group_mode":"dag",
                                  "sql_text":"SELECT * FROM ring.a USING builtin.passthrough_stream INTO stream.b"
                              })",
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_GROUP_SQL_TEXT_INVALID") != std::string::npos);

        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              R"({
                                  "execution_kind":"single",
                                  "sql_text":"SELECT * FROM ring.a USING builtin.passthrough_stream INTO stream.b;SELECT * FROM ring.c USING builtin.passthrough_stream INTO stream.d;"
                              })",
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_GROUP_SQL_TEXT_INVALID") != std::string::npos);

        // Single execute plan-stage validation error should still return typed error contract.
        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              R"({
                                  "execution_kind":"single",
                                  "sql_text":"SELECT * FROM ring.in INTO stream.out"
                              })",
                              rsp),
                  error::BAD_REQUEST);
        rapidjson::Document single_plan_err_doc;
        single_plan_err_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!single_plan_err_doc.HasParseError() && single_plan_err_doc.IsObject());
        ASSERT_TRUE(single_plan_err_doc.HasMember("error_code") && single_plan_err_doc["error_code"].IsString());
        ASSERT_TRUE(single_plan_err_doc.HasMember("error_stage") && single_plan_err_doc["error_stage"].IsString());
        ASSERT_EQ(std::string(single_plan_err_doc["error_code"].GetString()), "SQL_TEXT_INVALID");
        ASSERT_EQ(std::string(single_plan_err_doc["error_stage"].GetString()), "parse");

        // sql_text split error should expose 0-based sql_index.
        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              R"({
                                  "execution_kind":"single",
                                  "sql_text":"SELECT * FROM ring.in USING builtin.passthrough_stream INTO stream.out;;SELECT * FROM ring.in USING builtin.passthrough_stream INTO stream.out;"
                              })",
                              rsp),
                  error::BAD_REQUEST);
        rapidjson::Document split_doc;
        split_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!split_doc.HasParseError() && split_doc.IsObject());
        ASSERT_TRUE(split_doc.HasMember("error_code") && split_doc["error_code"].IsString());
        ASSERT_EQ(std::string(split_doc["error_code"].GetString()), "STREAM_GROUP_SQL_TEXT_INVALID");
        ASSERT_TRUE(split_doc.HasMember("sql_index") && split_doc["sql_index"].IsUint64());
        ASSERT_EQ(split_doc["sql_index"].GetUint64(), 1u);

        // Group node parse error should expose 0-based sql_index.
        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              R"({
                                  "execution_kind":"group",
                                  "group_mode":"dag",
                                  "sql_text":"SELECT * FROM ring.in USING builtin.passthrough_stream INTO stream.out;SELECT FROM ring.in USING builtin.passthrough_stream INTO stream.out;"
                              })",
                              rsp),
                  error::BAD_REQUEST);
        rapidjson::Document node_parse_doc;
        node_parse_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!node_parse_doc.HasParseError() && node_parse_doc.IsObject());
        ASSERT_TRUE(node_parse_doc.HasMember("error_code") && node_parse_doc["error_code"].IsString());
        ASSERT_EQ(std::string(node_parse_doc["error_code"].GetString()), "STREAM_GROUP_DAG_INVALID");
        ASSERT_TRUE(node_parse_doc.HasMember("sql_index") && node_parse_doc["sql_index"].IsUint64());
        ASSERT_EQ(node_parse_doc["sql_index"].GetUint64(), 1u);

        // timeout_s must not exceed max_stream_group_timeout_s (default 86400).
        ASSERT_EQ(stream_exec("/scheduler/stream/execute",
                              R"({
                                  "execution_kind":"group",
                                  "group_mode":"dag",
                                  "timeout_s":86401,
                                  "sql_text":"SELECT * FROM ring.in USING builtin.passthrough_stream INTO stream.out;SELECT * FROM ring.in USING builtin.passthrough_stream INTO stream.out;"
                              })",
                              rsp),
                  error::BAD_REQUEST);
        ASSERT_TRUE(rsp.find("STREAM_GROUP_SQL_TEXT_INVALID") != std::string::npos);
        ASSERT_TRUE(rsp.find("max_stream_group_timeout_s") != std::string::npos);
    }
    std::puts("[PASS] T52");

    // T53: Hybrid Group DAG（stream -> batch）执行与 node_kind/sql_index 可观测
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string src_name = "hybrid_src_" + suffix;
        const std::string mid_df_name = "hybrid_mid_" + suffix;
        const std::string out_df_name = "hybrid_out_" + suffix;

        auto make_add_ring_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(256);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src_name), rsp), error::OK);
        auto* src = stream_factory->Get("ring", src_name.c_str());
        ASSERT_TRUE(src != nullptr);

        const std::string sql1 =
            "SELECT * FROM ring." + src_name + " USING builtin.passthrough_stream INTO dataframe." + mid_df_name;
        const std::string sql2 = "SELECT * FROM dataframe." + mid_df_name + " INTO dataframe." + out_df_name;
        const std::string group_sql_text = sql1 + ";\n" + sql2 + ";";

        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("sql_text");
        w.String(group_sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::OK);
        const std::string group_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!group_task_id.empty());

        ASSERT_EQ(src->Put(MakeStreamBatch(41), 5001), 0);
        ASSERT_EQ(src->Put(MakeStreamBatch(42), 5002), 0);
        src->CloseStream();

        bool done = false;
        for (int i = 0; i < 800; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(group_task_id), status_rsp), error::OK);
            rapidjson::Document status_doc;
            status_doc.Parse(status_rsp.c_str());
            ASSERT_TRUE(!status_doc.HasParseError() && status_doc.IsObject());
            ASSERT_TRUE(status_doc.HasMember("nodes") && status_doc["nodes"].IsArray());
            ASSERT_EQ(status_doc["nodes"].Size(), 2u);
            for (const auto& node : status_doc["nodes"].GetArray()) {
                ASSERT_TRUE(node.IsObject());
                ASSERT_TRUE(node.HasMember("node_kind") && node["node_kind"].IsString());
                ASSERT_TRUE(node.HasMember("sql_index") && node["sql_index"].IsUint64());
                ASSERT_TRUE(node.HasMember("phase") && node["phase"].IsString());
            }
            const std::string st = ParseStatus(status_rsp);
            if (st == "stopped" || st == "failed" || st == "cancelled") {
                ASSERT_EQ(st, "stopped");
                done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(done);

        auto out_ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(out_df_name.c_str()));
        ASSERT_TRUE(out_ch != nullptr);
        DataFrame out;
        ASSERT_EQ(out_ch->Read(&out), 0);
        ASSERT_EQ(out.RowCount(), 2);
    }
    std::puts("[PASS] T53");

    // T54: Hybrid Group DAG（batch -> stream -> batch）三段式执行
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string seed_df_name = "hybrid_seed_df_" + suffix;
        const std::string stage_stream_name = "hybrid_stage_stream_" + suffix;
        const std::string stage_df_name = "hybrid_stage_df_" + suffix;
        const std::string out_df_name = "hybrid_out_df_" + suffix;

        auto make_add_ring_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(512);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(stage_stream_name), rsp), error::OK);
        auto* stage_stream = stream_factory->Get("ring", stage_stream_name.c_str());
        ASSERT_TRUE(stage_stream != nullptr);
        while (true) {
            PollEvent ev = stage_stream->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.src INTO dataframe." + seed_df_name), rsp),
                  error::OK);

        const std::string sql1 = "SELECT * FROM dataframe." + seed_df_name + " INTO ring." + stage_stream_name;
        const std::string sql2 = "SELECT * FROM ring." + stage_stream_name +
                                 " USING builtin.passthrough_stream INTO dataframe." + stage_df_name;
        const std::string sql3 = "SELECT * FROM dataframe." + stage_df_name + " INTO dataframe." + out_df_name;
        const std::string group_sql_text = sql1 + ";\n" + sql2 + ";\n" + sql3 + ";";

        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("sql_text");
        w.String(group_sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::OK);
        const std::string group_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!group_task_id.empty());

        bool done = false;
        for (int i = 0; i < 1000; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(group_task_id), status_rsp), error::OK);
            rapidjson::Document status_doc;
            status_doc.Parse(status_rsp.c_str());
            ASSERT_TRUE(!status_doc.HasParseError() && status_doc.IsObject());
            ASSERT_TRUE(status_doc.HasMember("runtime_kind") && status_doc["runtime_kind"].IsString());
            ASSERT_EQ(std::string(status_doc["runtime_kind"].GetString()), "group");
            ASSERT_TRUE(status_doc.HasMember("nodes") && status_doc["nodes"].IsArray());
            ASSERT_EQ(status_doc["nodes"].Size(), 3u);

            bool seen_batch = false;
            bool seen_stream = false;
            for (const auto& node : status_doc["nodes"].GetArray()) {
                ASSERT_TRUE(node.IsObject());
                ASSERT_TRUE(node.HasMember("node_kind") && node["node_kind"].IsString());
                ASSERT_TRUE(node.HasMember("sql_index") && node["sql_index"].IsUint64());
                ASSERT_TRUE(node.HasMember("phase") && node["phase"].IsString());
                const std::string node_kind = node["node_kind"].GetString();
                if (node_kind == "batch") seen_batch = true;
                if (node_kind == "stream") seen_stream = true;
            }
            ASSERT_TRUE(seen_batch);
            ASSERT_TRUE(seen_stream);

            const std::string st = ParseStatus(status_rsp);
            if (st == "stopped" || st == "failed" || st == "cancelled") {
                ASSERT_EQ(st, "stopped");
                done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(done);

        auto out_ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(out_df_name.c_str()));
        ASSERT_TRUE(out_ch != nullptr);
        DataFrame out;
        ASSERT_EQ(out_ch->Read(&out), 0);
        ASSERT_EQ(out.RowCount(), 3);
    }
    std::puts("[PASS] T54");

    // T54.2: Hybrid Group DAG（batch -> stream_hub(split) -> stream selector）可省略 USING
    {
        std::string rsp;

        const std::string seed_df_name = "hub_seed_df_" + suffix;
        const std::string hub_name = "hub_split_" + suffix;
        const std::string out0_name = "hub_out0_" + suffix;
        const std::string out1_name = "hub_out1_" + suffix;
        const std::string out2_name = "hub_out2_" + suffix;
        const std::string out3_name = "hub_out3_" + suffix;

        auto make_add_hub_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("stream_hub");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("mode");
            w.String("split");
            w.Key("partition_count");
            w.Int(4);
            w.Key("partition_ring_mode");
            w.String("spsc");
            w.Key("partition_ring_size");
            w.Int(256);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_hub_req(hub_name), rsp), error::OK);
        ASSERT_EQ(exec("/scheduler/batch/execute",
                       MakeReq("SELECT * FROM sqlite.local.src INTO dataframe." + seed_df_name), rsp),
                  error::OK);

        const std::string sql1 = "SELECT * FROM dataframe." + seed_df_name + " INTO stream_hub." + hub_name;
        const std::string sql2 = "SELECT * FROM stream_hub." + hub_name + "[0] INTO dataframe." + out0_name;
        const std::string sql3 = "SELECT * FROM stream_hub." + hub_name + "[1] INTO dataframe." + out1_name;
        const std::string sql4 = "SELECT * FROM stream_hub." + hub_name + "[2] INTO dataframe." + out2_name;
        const std::string sql5 = "SELECT * FROM stream_hub." + hub_name + "[3] INTO dataframe." + out3_name;
        const std::string group_sql_text = sql1 + ";\n" + sql2 + ";\n" + sql3 + ";\n" + sql4 + ";\n" + sql5 + ";";

        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("sql_text");
        w.String(group_sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::OK);
        const std::string group_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!group_task_id.empty());

        bool done = false;
        for (int i = 0; i < 1200; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(group_task_id), status_rsp), error::OK);
            const std::string st = ParseStatus(status_rsp);
            if (st == "stopped" || st == "failed" || st == "cancelled") {
                ASSERT_EQ(st, "stopped");
                done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(done);

        int total_rows = 0;
        int non_empty_count = 0;
        const std::string out_names[] = {out0_name, out1_name, out2_name, out3_name};
        for (const auto& out_name : out_names) {
            auto out_ch = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get(out_name.c_str()));
            ASSERT_TRUE(out_ch != nullptr);
            DataFrame out;
            ASSERT_EQ(out_ch->Read(&out), 0);
            total_rows += static_cast<int>(out.RowCount());
            if (out.RowCount() > 0) ++non_empty_count;
        }
        ASSERT_EQ(total_rows, 3);
        ASSERT_TRUE(non_empty_count >= 1);
    }
    std::puts("[PASS] T54.2");

    // T54.1: 非 root 同源分支自动构建 share_set（stream.mid -> n2/n3）
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string src_name = "non_root_share_src_" + suffix;
        const std::string mid_name = "non_root_share_mid_" + suffix;
        const std::string out1_name = "non_root_share_out1_" + suffix;
        const std::string out2_name = "non_root_share_out2_" + suffix;

        auto make_add_ring_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(256);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(mid_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out1_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out2_name), rsp), error::OK);

        auto* src = stream_factory->Get("ring", src_name.c_str());
        auto* out1 = stream_factory->Get("ring", out1_name.c_str());
        auto* out2 = stream_factory->Get("ring", out2_name.c_str());
        ASSERT_TRUE(src != nullptr);
        ASSERT_TRUE(out1 != nullptr);
        ASSERT_TRUE(out2 != nullptr);

        while (true) {
            PollEvent ev = out1->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }
        while (true) {
            PollEvent ev = out2->PollNext(0);
            if (ev.kind != PollEventKind::kData) break;
        }

        const std::string sql1 =
            "SELECT * FROM ring." + src_name + " USING builtin.passthrough_stream INTO stream." + mid_name;
        const std::string sql2 =
            "SELECT * FROM stream." + mid_name + " USING builtin.passthrough_stream INTO stream." + out1_name;
        const std::string sql3 =
            "SELECT * FROM stream." + mid_name + " USING builtin.passthrough_stream INTO stream." + out2_name;
        const std::string group_sql_text = sql1 + ";\n" + sql2 + ";\n" + sql3 + ";";

        rapidjson::StringBuffer req_buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(req_buf);
        w.StartObject();
        w.Key("execution_kind");
        w.String("group");
        w.Key("group_mode");
        w.String("dag");
        w.Key("sql_text");
        w.String(group_sql_text.c_str());
        w.EndObject();

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", req_buf.GetString(), rsp), error::OK);
        rapidjson::Document submit_doc;
        submit_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!submit_doc.HasParseError() && submit_doc.IsObject());
        ASSERT_TRUE(submit_doc.HasMember("share_set_count") && submit_doc["share_set_count"].IsUint());
        ASSERT_EQ(submit_doc["share_set_count"].GetUint(), 1u);
        const std::string group_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!group_task_id.empty());

        ASSERT_EQ(src->Put(MakeStreamBatch(3101), 9101), 0);
        ASSERT_EQ(src->Put(MakeStreamBatch(3102), 9102), 0);
        ASSERT_EQ(src->Put(MakeStreamBatch(3103), 9103), 0);
        src->CloseStream();

        bool status_observed = false;
        for (int i = 0; i < 1000; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(group_task_id), status_rsp), error::OK);
            rapidjson::Document status_doc;
            status_doc.Parse(status_rsp.c_str());
            ASSERT_TRUE(!status_doc.HasParseError() && status_doc.IsObject());
            ASSERT_TRUE(status_doc.HasMember("share_sets") && status_doc["share_sets"].IsArray());
            ASSERT_EQ(status_doc["share_sets"].Size(), 1u);
            const std::string st = ParseStatus(status_rsp);
            if (st == "running" || st == "preparing" || st == "stopping" || st == "stopped" || st == "failed" ||
                st == "cancelled") {
                status_observed = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(status_observed);

        int rows1 = 0;
        int rows2 = 0;
        for (int i = 0; i < 400 && (rows1 < 3 || rows2 < 3); ++i) {
            PollEvent ev1 = out1->PollNext(10);
            if (ev1.kind == PollEventKind::kData && ev1.batch.data) {
                rows1 += static_cast<int>(ev1.batch.data->num_rows());
            }
            PollEvent ev2 = out2->PollNext(10);
            if (ev2.kind == PollEventKind::kData && ev2.batch.data) {
                rows2 += static_cast<int>(ev2.batch.data->num_rows());
            }
        }
        ASSERT_EQ(rows1, 3);
        ASSERT_EQ(rows2, 3);

        std::string stop_rsp;
        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq(group_task_id), stop_rsp), error::OK);
        ASSERT_EQ(ParseStatus(stop_rsp), "stopped");
    }
    std::puts("[PASS] T54.1");

    // T60/T61/T62: 同源跨任务共享 + late join + stop 隔离
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string src_name = "late_join_src_" + suffix;
        const std::string out1_name = "late_join_out1_" + suffix;
        const std::string out2_name = "late_join_out2_" + suffix;

        auto make_add_ring_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(256);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out1_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out2_name), rsp), error::OK);

        auto* src = stream_factory->Get("ring", src_name.c_str());
        auto* out1 = stream_factory->Get("ring", out1_name.c_str());
        auto* out2 = stream_factory->Get("ring", out2_name.c_str());
        ASSERT_TRUE(src != nullptr);
        ASSERT_TRUE(out1 != nullptr);
        ASSERT_TRUE(out2 != nullptr);

        auto drain_channel = [](IStreamChannel* ch) {
            if (!ch) return;
            while (true) {
                PollEvent ev = ch->PollNext(0);
                if (ev.kind != PollEventKind::kData) break;
            }
        };
        drain_channel(out1);
        drain_channel(out2);

        const std::string sql1 =
            "SELECT * FROM ring." + src_name + " USING builtin.passthrough_stream INTO stream." + out1_name;
        const std::string sql2 =
            "SELECT * FROM ring." + src_name + " USING builtin.passthrough_stream INTO stream." + out2_name;

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", MakeStreamReq(sql1), rsp), error::OK);
        const std::string task1 = ParseTaskId(rsp);
        ASSERT_TRUE(!task1.empty());

        bool task1_ready = false;
        for (int i = 0; i < 200; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task1), status_rsp), error::OK);
            const std::string st = ParseStatus(status_rsp);
            if (st == "running" || st == "submitted") {
                task1_ready = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(task1_ready);

        ASSERT_EQ(src->Put(MakeStreamBatch(5001), 8001), 0);

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", MakeStreamReq(sql2), rsp), error::OK);
        const std::string task2 = ParseTaskId(rsp);
        ASSERT_TRUE(!task2.empty());

        bool task2_ready = false;
        for (int i = 0; i < 200; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task2), status_rsp), error::OK);
            const std::string st = ParseStatus(status_rsp);
            if (st == "running" || st == "submitted") {
                task2_ready = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(task2_ready);

        {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task2), status_rsp), error::OK);
            rapidjson::Document status_doc;
            status_doc.Parse(status_rsp.c_str());
            ASSERT_TRUE(!status_doc.HasParseError() && status_doc.IsObject());
            ASSERT_TRUE(status_doc.HasMember("shared_hub_id") && status_doc["shared_hub_id"].IsString());
            ASSERT_TRUE(std::string(status_doc["shared_hub_id"].GetString()).size() > 0);
            ASSERT_TRUE(status_doc.HasMember("shared_source_keys") && status_doc["shared_source_keys"].IsArray());
            ASSERT_TRUE(status_doc["shared_source_keys"].Size() >= 1u);
            ASSERT_TRUE(status_doc.HasMember("subscriber_count") && status_doc["subscriber_count"].IsUint());
            ASSERT_TRUE(status_doc["subscriber_count"].GetUint() >= 2u);
            ASSERT_TRUE(status_doc.HasMember("subscriber_stats") && status_doc["subscriber_stats"].IsArray());
            ASSERT_TRUE(status_doc["subscriber_stats"].Size() >= 2u);
            for (const auto& item : status_doc["subscriber_stats"].GetArray()) {
                ASSERT_TRUE(item.IsObject());
                ASSERT_TRUE(item.HasMember("lag") && item["lag"].IsUint64());
            }
        }

        auto drain_values = [](IStreamChannel* ch, std::vector<int64_t>* out) {
            if (!ch || !out) return;
            while (true) {
                PollEvent ev = ch->PollNext(0);
                if (ev.kind != PollEventKind::kData || !ev.batch.data) break;
                auto col = ev.batch.data->column(0);
                auto arr = std::dynamic_pointer_cast<arrow::Int64Array>(col);
                if (!arr) continue;
                for (int64_t r = 0; r < arr->length(); ++r) {
                    if (arr->IsValid(r)) out->push_back(arr->Value(r));
                }
            }
        };
        auto contains_value = [](const std::vector<int64_t>& values, int64_t v) {
            return std::find(values.begin(), values.end(), v) != values.end();
        };

        std::vector<int64_t> vals1_acc;
        std::vector<int64_t> vals2_acc;

        ASSERT_EQ(src->Put(MakeStreamBatch(5002), 8002), 0);
        bool both_seen_5002 = false;
        for (int i = 0; i < 300; ++i) {
            drain_values(out1, &vals1_acc);
            drain_values(out2, &vals2_acc);
            if (contains_value(vals1_acc, 5002) && contains_value(vals2_acc, 5002)) {
                both_seen_5002 = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(both_seen_5002);

        std::string stop_rsp;
        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq(task1), stop_rsp), error::OK);
        bool task1_stopped = false;
        for (int i = 0; i < 300; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task1), status_rsp), error::OK);
            const std::string st = ParseStatus(status_rsp);
            if (st == "stopped" || st == "cancelled" || st == "failed") {
                ASSERT_EQ(st, "stopped");
                task1_stopped = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(task1_stopped);

        ASSERT_EQ(src->Put(MakeStreamBatch(5003), 8003), 0);
        src->CloseStream();

        bool task2_done = false;
        for (int i = 0; i < 600; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(task2), status_rsp), error::OK);
            const std::string st = ParseStatus(status_rsp);
            if (st == "stopped" || st == "cancelled" || st == "failed") {
                ASSERT_EQ(st, "stopped");
                task2_done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(task2_done);

        auto collect_values = [](IStreamChannel* ch) {
            std::vector<int64_t> values;
            for (int i = 0; i < 400; ++i) {
                PollEvent ev = ch->PollNext(10);
                if (ev.kind == PollEventKind::kData && ev.batch.data) {
                    auto col = ev.batch.data->column(0);
                    auto arr = std::dynamic_pointer_cast<arrow::Int64Array>(col);
                    if (!arr) continue;
                    for (int64_t r = 0; r < arr->length(); ++r) {
                        if (arr->IsValid(r)) values.push_back(arr->Value(r));
                    }
                    continue;
                }
                if (ev.kind == PollEventKind::kEof || ev.kind == PollEventKind::kDrainedAfterCancel) {
                    break;
                }
            }
            return values;
        };

        std::vector<int64_t> vals1 = std::move(vals1_acc);
        std::vector<int64_t> vals2 = std::move(vals2_acc);
        auto vals1_tail = collect_values(out1);
        auto vals2_tail = collect_values(out2);
        vals1.insert(vals1.end(), vals1_tail.begin(), vals1_tail.end());
        vals2.insert(vals2.end(), vals2_tail.begin(), vals2_tail.end());

        ASSERT_TRUE(contains_value(vals1, 5001));
        ASSERT_TRUE(contains_value(vals1, 5002));
        ASSERT_TRUE(contains_value(vals2, 5002));
        ASSERT_TRUE(contains_value(vals2, 5003));
        ASSERT_TRUE(!contains_value(vals2, 5001));
    }
    std::puts("[PASS] T60/T61/T62");

    // T68: 跨任务共享 source 慢消费者背压可观测（drop + lag）
    {
        std::string rsp;
        ASSERT_EQ(op_registry->Register("custom.slow_passthrough_stream",
                                        []() -> IOperator* { return new SlowPassthroughStreamOperator(); }),
                  0);
        ASSERT_EQ(upsert_batch("/operators/upsert_batch", R"({
            "operators":[
                {
                    "category":"custom",
                    "name":"slow_passthrough_stream",
                    "type":"cpp",
                    "source":"e2e",
                    "description":"e2e slow passthrough stream",
                    "position":"DATA"
                }
            ]
        })",
                               rsp),
                  error::OK);
        ASSERT_EQ(activate("/operators/activate", R"({"name":"custom.slow_passthrough_stream"})", rsp), error::OK);
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string src_name = "late_join_pressure_src_" + suffix;
        const std::string out_fast_name = "late_join_pressure_fast_" + suffix;
        const std::string out_slow_name = "late_join_pressure_slow_" + suffix;

        auto make_add_ring_req = [](const std::string& name, int ring_size) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(ring_size);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src_name, 16384), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out_fast_name, 16384), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out_slow_name, 16384), rsp), error::OK);

        auto* src = stream_factory->Get("ring", src_name.c_str());
        ASSERT_TRUE(src != nullptr);

        const std::string sql_fast =
            "SELECT * FROM ring." + src_name + " USING builtin.passthrough_stream INTO stream." + out_fast_name;
        const std::string sql_slow =
            "SELECT * FROM ring." + src_name + " USING custom.slow_passthrough_stream INTO stream." + out_slow_name;

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", MakeStreamReq(sql_fast), rsp), error::OK);
        const std::string fast_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!fast_task_id.empty());

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", MakeStreamReq(sql_slow), rsp), error::OK);
        const std::string slow_task_id = ParseTaskId(rsp);
        ASSERT_TRUE(!slow_task_id.empty());

        bool fast_ready = false;
        bool slow_ready = false;
        for (int i = 0; i < 300; ++i) {
            if (!fast_ready) {
                std::string status_rsp;
                ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(fast_task_id), status_rsp), error::OK);
                const std::string st = ParseStatus(status_rsp);
                if (st == "running" || st == "submitted") fast_ready = true;
            }
            if (!slow_ready) {
                std::string status_rsp;
                ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(slow_task_id), status_rsp), error::OK);
                const std::string st = ParseStatus(status_rsp);
                if (st == "running" || st == "submitted") slow_ready = true;
            }
            if (fast_ready && slow_ready) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(fast_ready);
        ASSERT_TRUE(slow_ready);

        constexpr int kInputBatches = 3200;
        int accepted_batches = 0;
        for (int i = 0; i < kInputBatches; ++i) {
            if (src->Put(MakeStreamBatch(700000 + i), 9000 + i) == 0) {
                ++accepted_batches;
            }
        }
        ASSERT_TRUE(accepted_batches > 0);

        bool observed_drop = false;
        bool observed_lag = false;
        for (int i = 0; i < 500; ++i) {
            std::string status_rsp;
            ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(slow_task_id), status_rsp), error::OK);
            rapidjson::Document status_doc;
            status_doc.Parse(status_rsp.c_str());
            ASSERT_TRUE(!status_doc.HasParseError() && status_doc.IsObject());
            ASSERT_TRUE(status_doc.HasMember("subscriber_stats") && status_doc["subscriber_stats"].IsArray());
            for (const auto& item : status_doc["subscriber_stats"].GetArray()) {
                ASSERT_TRUE(item.IsObject());
                ASSERT_TRUE(item.HasMember("runtime_task_id") && item["runtime_task_id"].IsString());
                ASSERT_TRUE(item.HasMember("dropped_batches") && item["dropped_batches"].IsUint64());
                ASSERT_TRUE(item.HasMember("lag") && item["lag"].IsUint64());
                if (std::string(item["runtime_task_id"].GetString()) == slow_task_id) {
                    if (item["dropped_batches"].GetUint64() > 0) observed_drop = true;
                    if (item["lag"].GetUint64() > 0) observed_lag = true;
                }
            }
            if (observed_drop && observed_lag) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        src->CloseStream();

        bool fast_done = false;
        bool slow_done = false;
        for (int i = 0; i < 2000; ++i) {
            if (!fast_done) {
                std::string status_rsp;
                ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(fast_task_id), status_rsp), error::OK);
                const std::string st = ParseStatus(status_rsp);
                if (st == "stopped" || st == "cancelled" || st == "failed") {
                    ASSERT_EQ(st, "stopped");
                    fast_done = true;
                }
            }
            if (!slow_done) {
                std::string status_rsp;
                ASSERT_EQ(stream_status("/scheduler/stream/status", MakeTaskReq(slow_task_id), status_rsp), error::OK);
                const std::string st = ParseStatus(status_rsp);
                if (st == "stopped" || st == "cancelled" || st == "failed") {
                    ASSERT_EQ(st, "stopped");
                    slow_done = true;
                }
            }
            if (fast_done && slow_done) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(fast_done);
        ASSERT_TRUE(slow_done);
        ASSERT_TRUE(observed_drop);
        ASSERT_TRUE(observed_lag);
    }
    std::puts("[PASS] T68");

    // T66/T67: WHERE 同签名共享成功，异签名显式拒绝
    {
        std::string rsp;
        ASSERT_EQ(activate("/operators/activate", R"({"name":"builtin.passthrough_stream"})", rsp), error::OK);

        const std::string src_name = "where_src_" + suffix;
        const std::string out1_name = "where_out1_" + suffix;
        const std::string out2_name = "where_out2_" + suffix;
        const std::string out3_name = "where_out3_" + suffix;

        auto make_add_ring_req = [](const std::string& name) {
            rapidjson::StringBuffer buf;
            rapidjson::Writer<rapidjson::StringBuffer> w(buf);
            w.StartObject();
            w.Key("type");
            w.String("ring");
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("both");
            w.Key("options");
            w.StartObject();
            w.Key("ring_mode");
            w.String("spsc");
            w.Key("ring_size");
            w.Int(256);
            w.Key("overflow");
            w.String("drop");
            w.Key("finite");
            w.Bool(false);
            w.EndObject();
            w.EndObject();
            return std::string(buf.GetString());
        };

        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(src_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out1_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out2_name), rsp), error::OK);
        ASSERT_EQ(stream_add("/channels/stream/add", make_add_ring_req(out3_name), rsp), error::OK);

        auto* src = stream_factory->Get("ring", src_name.c_str());
        ASSERT_TRUE(src != nullptr);

        const std::string where_sql_1 = "SELECT * FROM ring." + src_name +
                                        " WHERE v >= 0 USING builtin.passthrough_stream INTO stream." + out1_name;
        const std::string where_sql_2 = "SELECT * FROM ring." + src_name +
                                        " WHERE v >= 0 USING builtin.passthrough_stream INTO stream." + out2_name;
        const std::string where_sql_3 = "SELECT * FROM ring." + src_name +
                                        " WHERE v >= 1 USING builtin.passthrough_stream INTO stream." + out3_name;

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", MakeStreamReq(where_sql_1), rsp), error::OK);
        const std::string task_same_1 = ParseTaskId(rsp);
        ASSERT_TRUE(!task_same_1.empty());

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", MakeStreamReq(where_sql_2), rsp), error::OK);
        const std::string task_same_2 = ParseTaskId(rsp);
        ASSERT_TRUE(!task_same_2.empty());

        ASSERT_EQ(stream_exec("/scheduler/stream/execute", MakeStreamReq(where_sql_3), rsp), error::CONFLICT);
        rapidjson::Document mismatch_doc;
        mismatch_doc.Parse(rsp.c_str());
        ASSERT_TRUE(!mismatch_doc.HasParseError() && mismatch_doc.IsObject());
        ASSERT_TRUE(mismatch_doc.HasMember("error_code") && mismatch_doc["error_code"].IsString());
        ASSERT_EQ(std::string(mismatch_doc["error_code"].GetString()), "SHARED_SOURCE_WHERE_MISMATCH");

        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq(task_same_1), rsp), error::OK);
        ASSERT_EQ(stream_stop("/scheduler/stream/stop", MakeTaskReq(task_same_2), rsp), error::OK);
        src->CloseStream();
    }
    std::puts("[PASS] T66/T67");

    // StopAll must cancel and join an input creation call before unloading plugins.
    database_input_provider.trace = {};
    database_input_provider.trace.failure = 13;
    auto unload_gate = std::make_shared<DatabaseInputGate>();
    database_input_provider.trace.gate = unload_gate;
    {
        auto submit = FindRouteHandler(loader, "POST", "/scheduler/batch/submit");
        std::string response;
        ASSERT_EQ(submit("/scheduler/batch/submit",
                         "{\"runtime_task_id\":\"database-unload-cancel\",\"sql_text\":\"SELECT * FROM sqlite.local "
                         "USING test.database_input INTO dataframe.database_unload_cancel\"}",
                         response),
                  error::OK);
        std::unique_lock<std::mutex> lock(unload_gate->mutex);
        ASSERT_TRUE(unload_gate->cv.wait_for(lock, std::chrono::seconds(3), [&] { return unload_gate->entered; }));
    }
    auto query_after_stop = FindRouteHandler(loader, "POST", "/scheduler/stream/status");
    auto batch_query_after_stop = FindRouteHandler(loader, "POST", "/scheduler/batch/status");
    exec = fnRouterHandler();
    stream_exec = fnRouterHandler();
    stream_stop = fnRouterHandler();
    stream_status = fnRouterHandler();
    stream_list = fnRouterHandler();
    stream_add = fnRouterHandler();
    stream_remove = fnRouterHandler();
    stream_reset = fnRouterHandler();
    stream_definitions_query = fnRouterHandler();
    sql_classify = fnRouterHandler();
    upload = fnRouterHandler();
    detail = fnRouterHandler();
    activate = fnRouterHandler();
    deactivate = fnRouterHandler();
    delete_operator = fnRouterHandler();
    upsert_batch = fnRouterHandler();
    loader->StopAll();
    std::string stopped_query;
    ASSERT_EQ(query_after_stop("/scheduler/stream/status", MakeTaskReq("shutdown_probe"), stopped_query),
              error::UNAVAILABLE);
    ASSERT_EQ(
        batch_query_after_stop("/scheduler/batch/status", R"({"runtime_task_id":"shutdown_probe"})", stopped_query),
        error::UNAVAILABLE);
    query_after_stop = fnRouterHandler();
    batch_query_after_stop = fnRouterHandler();
    ASSERT_TRUE(unload_gate->cancelled);
    ASSERT_EQ(database_input_provider.trace.task_released, 1);
    ASSERT_EQ(database_input_provider.trace.flushed, 0);
    ASSERT_EQ(database_input_provider.trace.input_released, 0);
    std::puts("[PASS] StopAll cancels and joins in-flight database initialization before plugin unload");
    loader->Unload();
    std::filesystem::remove(db_path);
    std::filesystem::remove(stream_cfg);
    std::filesystem::remove(stream_meta_db);
    std::filesystem::remove(pcap_ok);
    std::filesystem::remove(pcap_error);
    std::filesystem::remove(pcap_micro);
    std::filesystem::remove(pcap_nano);
    std::filesystem::remove(pcapng_offset);
    std::filesystem::remove(pcap_npm_basic);
    std::filesystem::remove(pcap_npm_http1);
    std::filesystem::remove(pcap_npm_tls);
    std::filesystem::remove(pcap_npm_icmp);
    std::filesystem::remove_all(data_dir);
    std::filesystem::remove_all(operator_db_dir);
    std::filesystem::remove_all(binaddon_upload_dir);

    std::puts("=== All Scheduler E2E tests passed ===");
    return 0;
}
