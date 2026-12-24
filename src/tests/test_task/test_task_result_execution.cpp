// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#ifdef FLOWSQL_AGGREGATE_PROBE
#include <tests/test_task/aggregate_probe.h>
#endif
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <framework/core/dataframe.h>
#include <framework/core/dataframe_channel.h>
#include <framework/interfaces/iblock_stream_channel.h>
#include <framework/interfaces/iblock_stream_schema.h>
#include <framework/interfaces/iblock_transform_execution_policy.h>
#include <framework/interfaces/iblock_transform_operator.h>
#include <framework/interfaces/ichannel_registry.h>
#include <framework/interfaces/idatabase_factory.h>
#include <framework/interfaces/ikafka_connection_service.h>
#include <framework/interfaces/ioperator_cancellation.h>
#include <framework/interfaces/ioperator_catalog.h>
#include <framework/interfaces/ioperator_registry.h>
#include <framework/interfaces/iresult_sink.h>
#include <framework/interfaces/irouter_handle.h>
#include <framework/interfaces/ischeduler_control_service.h>
#include <framework/interfaces/istream_window.h>
#include <framework/interfaces/itask_result_store.h>
#include <tests/test_task/window_fixture.h>
#include <unistd.h>
#include <atomic>
#include <cassert>
#include <common/loader.hpp>
#include <common/task_result_contract.hpp>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>

using namespace flowsql;
using namespace flowsql::dataset;

std::atomic<int> instances{0};
class AnalysisFixture : public IOperator, public IOperatorAnalysisOutput {
 public:
    std::string Category() override { return "resulttest"; }
    std::string Name() override { return "analysis"; }
    std::string Description() override { return "controlled three-table analysis"; }
    OperatorPosition Position() override { return OperatorPosition::DATA; }
    int Configure(const char*, const char*) override { return 0; }
    int Work(IChannel* input, IChannel* output) override {
        DataFrame frame;
        if (dynamic_cast<IDataFrameChannel*>(input)->Read(&frame)) return -1;
        const auto table = arrow::Table::FromRecordBatches({frame.ToArrow()}).ValueOrDie();
        analysis_.auxiliary = {{"explained", table->Slice(0, 2)}, {"loadings", table->Slice(0, 0)}};
        analysis_.basis_json = R"({"parameters":{"components":2},"n":3,"description":"受控测试结果"})";
        analysis_.views_json =
            R"([{"view_id":"scores","kind":"scatter","dataset_id":"primary","title":"得分","mapping":{"x":"f0","y":"f1"},"options":{"reference_lines":[{"axis":"y","value":0}]}}])";
        return dynamic_cast<IDataFrameChannel*>(output)->Write(&frame);
    }
    int CollectAnalysisOutput(AnalysisOutput* output, std::string*) override {
        *output = std::move(analysis_);
        return 0;
    }

 private:
    AnalysisOutput analysis_;
};

class FailureFixture : public AnalysisFixture {
 public:
    std::string Name() override { return "failure"; }
    int Work(IChannel*, IChannel*) override { return -1; }
    std::string LastError() override { return "controlled downstream failure"; }
};
std::weak_ptr<arrow::RecordBatch> cancelled_summary;
std::atomic<bool> slow_started{false}, slow_released_by_probe{false};
class CancellationFixture : public AnalysisFixture, public IOperatorCancellation {
 public:
    void SetCancellationProbe(std::function<bool()> probe) override { probe_ = std::move(probe); }
    std::string Name() override { return "slow"; }
    int Work(IChannel* input, IChannel*) override {
        DataFrame frame;
        assert(!dynamic_cast<IDataFrameChannel*>(input)->Read(&frame));
        cancelled_summary = frame.ToArrow();
        slow_started = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while ((!probe_ || !probe_()) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        slow_released_by_probe = probe_ && probe_();
        return -1;
    }

 private:
    std::function<bool()> probe_;
};

Json Call(PluginLoader* loader, const std::string& path, Json request, int expected = 0) {
    fnRouterHandler handler;
    loader->Traverse(IID_ROUTER_HANDLE, [&](void* p) {
        static_cast<IRouterHandle*>(p)->EnumRoutes([&](const auto& route) {
            if (route.uri == path) handler = route.handler;
        });
        return 0;
    });
    assert(handler);
    std::string response;
    const auto rc = handler(path, Encode(request), response);
    if (rc != expected) std::cerr << path << " " << rc << " " << response << '\n';
    assert(rc == expected);
    return task_results::Parse(response);
}
Json Object(std::initializer_list<std::pair<const char*, std::string>> fields) {
    Json result(rapidjson::kObjectType);
    for (const auto& [key, value] : fields) Set(result, key, value, result.GetAllocator());
    return result;
}
void AssertWritten(IDatabaseChannel* database, const char* table) {
    IBatchReader* raw = nullptr;
    const auto query = "SELECT COUNT(*),SUM(x),SUM(y) FROM " + std::string(table);
    assert(database->CreateReader(query.c_str(), &raw) == 0);
    const auto close = [](IBatchReader* reader) {
        reader->Close();
        reader->Release();
    };
    std::unique_ptr<IBatchReader, decltype(close)> reader(raw, close);
    const uint8_t* bytes = nullptr;
    size_t size = 0;
    assert(reader->Next(&bytes, &size) == 0);
    auto buffer = arrow::Buffer::FromString(std::string(reinterpret_cast<const char*>(bytes), size));
    const auto stream =
        arrow::ipc::RecordBatchStreamReader::Open(std::make_shared<arrow::io::BufferReader>(buffer)).ValueOrDie();
    const auto result = stream->ToTable().ValueOrDie();
    assert(result->num_rows() == 1 && result->column(0)->GetScalar(0).ValueOrDie()->ToString() == "3");
    assert(result->column(1)->GetScalar(0).ValueOrDie()->ToString() == "6");
    assert(std::stod(result->column(2)->GetScalar(0).ValueOrDie()->ToString()) == 12.0);
    assert(reader->Next(&bytes, &size) == 1);
}
class ControlledAggregateInput final : public DataFrameChannel {
 public:
    ControlledAggregateInput() : DataFrameChannel("dataframe", "controlled") {}
    int Read(IDataFrame* output) override {
        if (mode == Mode::Normal) return DataFrameChannel::Read(output);
        if (mode == Mode::Fail) return -1;
        started.set_value();
        assert(resume.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        return DataFrameChannel::Read(output);
    }
    enum class Mode { Normal, Fail, Pause };
    Mode mode = Mode::Normal;
    std::promise<void> started, resume;
};

void CheckFilterExecutionFailure(PluginLoader* loader, IChannelRegistry* channels) {
    // 当前 Arrow 接受同类型半精度字段绑定，但没有对应的 equal 计算内核。
    auto input = std::make_shared<DataFrameChannel>("dataframe", "half_values");
    DataFrame frame;
    auto values = arrow::MakeArrayOfNull(arrow::float16(), 1).ValueOrDie();
    frame.FromArrow(arrow::RecordBatch::Make(arrow::schema({arrow::field("v", values->type())}), 1, {values}));
    assert(input->Open() == 0 && input->Write(&frame) == 0 && channels->Register("half_values", input) == 0);
    const auto previous = channels->Get("totals");
    const std::string sql = "SELECT * FROM dataframe.half_values WHERE v = v INTO dataframe.totals";
    const auto failure = Call(loader, "/tasks/batch/execute", Object({{"sql_text", sql}, {"mode", "sync"}}));
    assert(Get(failure, "status") == "failed" && channels->Get("totals") == previous);
    assert(Get(failure, "error_stage") == "source_filter" && Get(failure, "error_code") == "SOURCE_FILTER_FAILED");
    assert(Get(failure, "error").find("source-stage filter execution failed") != std::string::npos);
    const auto detail = Call(loader, "/tasks/detail", Object({{"task_id", Get(failure, "task_id")}}));
    assert(Get(detail, "status") == "failed" && Get(detail, "error_message") == Get(failure, "error"));
    assert(Get(detail, "error_stage") == "source_filter" && Get(detail, "error_code") == "SOURCE_FILTER_FAILED");
}

void CheckInterruptedAggregation(PluginLoader* loader, IChannelRegistry* channels, DataFrame* frame) {
    auto input = std::make_shared<ControlledAggregateInput>();
    assert(input->Open() == 0 && input->Write(frame) == 0 && channels->Register("controlled", input) == 0);
    input->mode = ControlledAggregateInput::Mode::Fail;
    auto previous = channels->Get("totals");
    const std::string sql = "SELECT SUM(x) FROM dataframe.controlled USING builtin.passthrough INTO dataframe.totals";
    const auto failure = Call(loader, "/tasks/batch/execute", Object({{"sql_text", sql}, {"mode", "sync"}}));
    assert(Get(failure, "status") == "failed" && channels->Get("totals") == previous);
    assert(Encode(failure).find("aggregate_read") != std::string::npos);
    input->mode = ControlledAggregateInput::Mode::Pause;
    const auto task = Call(loader, "/tasks/batch/execute", Object({{"sql_text", sql}, {"mode", "async"}}));
    const auto id = Get(task, "task_id");
    assert(input->started.get_future().wait_for(std::chrono::seconds(3)) == std::future_status::ready);
    Call(loader, "/tasks/cancel", Object({{"task_id", id}}));
    input->resume.set_value();
    Json detail;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        detail = Call(loader, "/tasks/detail", Object({{"task_id", id}}));
        if (Get(detail, "status") == "cancelled") break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    assert(Get(detail, "status") == "cancelled" && detail["results"].Empty());
    assert(channels->Get("totals") == previous);
}

struct Runtime {
    PluginLoader* loader;
    ~Runtime() {
        auto* channels = static_cast<IChannelRegistry*>(loader->First(IID_CHANNEL_REGISTRY));
        if (channels) {
            std::vector<std::string> names;
            channels->List([&](const auto* name, auto) { names.emplace_back(name); });
            for (const auto& name : names) channels->Unregister(name.c_str());
        }
        loader->StopAll();
        assert(loader->Unload() == 0);
    }
};
// These channels expose binding metadata only. Any data access is a test failure.
struct PreviewDatabase final : IDatabaseChannel {
    int queries = 0, writes = 0;
    const char* Category() override { return "sqlite"; }
    const char* Name() override { return "readonly"; }
    const char* Type() override { return ChannelType::kDatabase; }
    const char* Schema() override { return ""; }
    int Open() override { return 0; }
    int Close() override { return 0; }
    bool IsOpened() const override { return true; }
    int Flush() override { return 0; }
    bool IsConnected() override { return true; }
    const char* GetLastError() override { return "unexpected database access"; }
    int CreateReader(const char*, IBatchReader**) override { return ++queries; }
    int CreateArrowReader(const char*, IArrowReader**) override { return ++queries; }
    int ExecuteQueryArrow(const char*, std::vector<std::shared_ptr<arrow::RecordBatch>>*) override { return ++queries; }
    int ExecuteSql(const char*) override { return ++queries; }
    int CreateWriter(const char*, IBatchWriter**) override { return ++writes; }
    int CreateArrowWriter(const char*, IArrowWriter**) override { return ++writes; }
    int WriteArrowBatches(const char*, const std::vector<std::shared_ptr<arrow::RecordBatch>>&) override {
        return ++writes;
    }
};
struct PreviewBindings final : IDatabaseChannelLeaseProvider,
                               IBlockStreamChannel,
                               IBlockStreamSchema,
                               IKafkaChannelCatalog,
                               IWindowSourceDefinition,
                               IWindowSinkFactory {
    bool SupportsPartitionedWindows() const override { return supported; }
    bool SupportsWindowTarget(const std::string& target) override {
        return target == "events.results" || target == "kafka.results";
    }
    const char* category = "kafka";
    bool supported = true;
    std::shared_ptr<PreviewDatabase> source = std::make_shared<PreviewDatabase>();
    int write_leases = 0, polls = 0;
    std::shared_ptr<IDatabaseChannel> AcquireChannel(const char*, const char* name) override {
        if (std::string(name) == "readonly") return source;
        ++write_leases;
        return {};
    }
    const char* Category() override { return category; }
    const char* Name() override { return "requests"; }
    const char* Type() override { return ChannelType::kBlockStream; }
    const char* Schema() override { return ""; }
    int Open() override { return 0; }
    int Close() override { return 0; }
    bool IsOpened() const override { return true; }
    int Flush() override { return 0; }
    bool IsFinished() const override { return false; }
    void Cancel() override {}
    int DescribeChannel(const char*, KafkaChannelDescription* out) override {
        out->role = "both";
        out->source_adapter_available = out->sink_adapter_available = true;
        return 0;
    }
    std::shared_ptr<arrow::Schema> ArrowSchema() const override {
        return arrow::schema({arrow::field("ts", arrow::int64()), arrow::field("app", arrow::utf8())});
    }
    BlockPollEvent PollBlock(int) override {
        ++polls;
        return {BlockPollEvent::kEof};
    }
    int ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>&) override { return 0; }
    int CreateWriter(const ResultSinkContext&, std::unique_ptr<IResultSinkWriter>*) override { return ++write_leases; }
};
struct DeclaredTransform final : IBlockTransformOperator, IBlockTransformExecutionPolicyProvider {
    int created = 0;
    std::string Category() const override { return "fixture"; }
    std::string Name() const override { return "declared"; }
    std::string Description() const override { return "read-only test policy"; }
    int CreateTask(const BlockTransformTaskConfig&, IBlockTransformTask**) override { return ++created; }
    void ReleaseTask(IBlockTransformTask*) override { assert(false); }
    int DescribeExecution(const BlockTransformExecutionRequest&, BlockTransformExecutionPolicy* output) const override {
        output->requires_async = true;
        output->continuous = true;
        output->foreground_schema = arrow::schema(
            {arrow::field("duration", arrow::int64(), false, arrow::key_value_metadata({"unit"}, {"ms"}))});
        return 0;
    }
};
void CheckPreviewIsolation(PluginLoader* loader, const std::string& root) {
    PreviewBindings bindings, telemetry;
    telemetry.category = "telemetry";
    DeclaredTransform transform;
    loader->Regist(IID_BLOCK_TRANSFORM_OPERATOR, static_cast<IBlockTransformOperator*>(&transform));
    Runtime runtime{loader};
    loader->Regist(IID_DATABASE_CHANNEL_LEASE_PROVIDER, static_cast<IDatabaseChannelLeaseProvider*>(&bindings));
    loader->Regist(IID_CHANNEL, static_cast<IChannel*>(&bindings));
    loader->Regist(IID_CHANNEL, static_cast<IChannel*>(&telemetry));
    loader->Regist(IID_KAFKA_CHANNEL_CATALOG, static_cast<IKafkaChannelCatalog*>(&bindings));
    loader->Regist(IID_RESULT_SINK_FACTORY, static_cast<IResultSinkFactory*>(&bindings));
    const char* libraries[]{SCHEDULER_PLUGIN_PATH, TASK_PLUGIN_PATH};
    const auto task = "db_path=" + root + "/preview.db";
    const auto scheduler = "result_dir=" + root + "/preview_results";
    const char* options[]{scheduler.c_str(), task.c_str()};
    assert(loader->Load(".", libraries, options, 2) == 0 && loader->StartAll() == 0);
    auto explain = [&](const std::string& sql) {
        return Call(loader, "/tasks/sql/analyze", Object({{"sql_text", "EXPLAIN " + sql}}));
    };
    auto db = explain(
        "SELECT city, SUM(amount) FROM sqlite.readonly.orders WHERE city != 'hidden-literal' GROUP BY city INTO "
        "sqlite.sink.saved");
    const auto& stages = db["plans"][0]["stages"];
    assert(stages.Size() == 4 && stages[1]["location"] == "source" && stages[2]["transfer"] == "summary");
    assert(Encode(db).find("hidden-literal") == std::string::npos);
    auto declared = explain("SELECT * FROM kafka.requests USING fixture.declared INTO dataframe.out");
    const auto& operation = declared["plans"][0]["stages"][1];
    assert(declared["plans"][0]["requires_async"].GetBool() && operation["materialization"] == "batch");
    assert(operation["fields"][0]["name"] == "duration" && operation["fields"][0]["unit"] == "ms" &&
           !transform.created);
    for (const char* tail : {" WATERMARK DELAY INTERVAL 0 SECOND", " INTO events.results",
                             " USING fixture.declared INTO sqlite.work.out"}) {
        const std::string finite =
            "EXPLAIN SELECT window_start,window_end,window_status,COUNT(*) AS n FROM sqlite.readonly.orders "
            "WINDOW TUMBLING(ts UNIT unix_ms, INTERVAL 1 SECOND)";
        Call(loader, "/tasks/sql/analyze", Object({{"sql_text", finite + tail}}), error::BAD_REQUEST);
    }
    auto managed = explain("SELECT * FROM kafka.requests USING fixture.declared INTO sqlite.sink");
    assert(managed["plans"][0]["stages"][2]["name"] == "sqlite.sink" && bindings.write_leases == 0);
    const auto incompatible =
        Call(loader, "/tasks/sql/analyze",
             Object({{"sql_text",
                      "EXPLAIN SELECT window_start,window_end,window_status,COUNT(*) AS n "
                      "FROM sqlite.readonly.orders WINDOW TUMBLING(ts UNIT unix_ms, INTERVAL 1 SECOND) "
                      "USING fixture.declared INTO dataframe.out"}}),
             error::BAD_REQUEST);
    assert(Get(incompatible, "error").find("fixture.declared") != std::string::npos && !transform.created);
    auto missing =
        Call(loader, "/tasks/sql/analyze",
             Object({{"sql_text", "EXPLAIN SELECT * FROM kafka.requests USING fixture.missing"}}), error::BAD_REQUEST);
    assert(Get(missing, "error").find("fixture.missing") != std::string::npos);
    const std::string query =
        "SELECT app, window_start, window_end, window_status, count(*) AS n FROM telemetry.requests GROUP BY app "
        "WINDOW "
        "TUMBLING(ts UNIT unix_ms, INTERVAL 5 MINUTE)";
    auto reject = [&](const std::string& suffix) {
        Call(loader, "/tasks/sql/analyze", Object({{"sql_text", "EXPLAIN " + query + suffix}}), error::BAD_REQUEST);
    };
    reject("");
    reject(" INTO dataframe.out");
    reject(" USING fixture.declared INTO events.results");
    telemetry.supported = false;
    reject(" INTO events.results");
    telemetry.supported = true;
    auto window = explain(query + " INTO events.results");
    auto kafka = explain(
        "SELECT app, window_start, window_end, window_status, count(*) AS n FROM kafka.requests GROUP BY app WINDOW "
        "TUMBLING(ts UNIT unix_ms, INTERVAL 5 MINUTE) INTO kafka.results");
    assert(kafka["plans"][0]["query_mode"] == "stream_window" && kafka["plans"][0]["requires_async"].GetBool());
    const auto& plan = window["plans"][0];
    assert(plan["query_mode"] == "stream_window");
    assert(plan["requires_async"].GetBool() && plan["stages"][1]["materialization"] == "state");
    assert(plan["stages"][0]["transfer"] == "detail" && plan["stages"][1]["location"] == "local");
    assert(Get(plan, "recovery").find("缺口") != std::string::npos);
    assert(bindings.source->queries == 0 && bindings.source->writes == 0 && bindings.write_leases == 0 &&
           bindings.polls == 0 && telemetry.polls == 0);
}
void CheckWindowExecution(PluginLoader* loader, const std::string& root) {
    const std::string query =
        "SELECT app, window_start, window_end, window_status, COUNT(*) AS n, COUNT(ms) AS valid_n, "
        "SUM(ms) AS total_ms, AVG(ms) AS avg_ms FROM telemetry.requests WHERE ms IS NULL OR ms >= 0 "
        "GROUP BY app WINDOW TUMBLING(ts UNIT unix_ms, INTERVAL 5 MINUTE) "
        "WATERMARK DELAY INTERVAL 0 SECOND INTO events.summary";
    flowsql::test::WindowFixture fixture;
    Runtime runtime{loader};
    loader->Regist(IID_CHANNEL, static_cast<IChannel*>(&fixture.definition));
    loader->Regist(IID_BLOCK_STREAM_READER_FACTORY, static_cast<IBlockStreamReaderFactory*>(&fixture));
    loader->Regist(IID_RESULT_SINK_FACTORY, static_cast<IResultSinkFactory*>(&fixture));
    const char* libs[]{CONFIG_CHANNEL_PLUGIN_PATH, BUILTIN_PLUGIN_PATH, CATALOG_PLUGIN_PATH, SCHEDULER_PLUGIN_PATH,
                       TASK_PLUGIN_PATH};
    const auto config = "db_path=" + root + "/window-config.db";
    const auto catalog = "data_dir=" + root + "/window-frames;operator_db_path=" + root + "/window-catalog.db";
    const auto task = "db_path=" + root + "/window.db";
    const auto scheduler = "result_dir=" + root + "/windows";
    const char* options[]{config.c_str(), nullptr, catalog.c_str(), scheduler.c_str(), task.c_str()};
    assert(loader->Load(".", libs, options, 5) == 0 && loader->StartAll() == 0);
    const auto sync =
        Call(loader, "/tasks/batch/execute", Object({{"sql_text", query}, {"mode", "sync"}}), error::BAD_REQUEST);
    assert(sync["error_code"] == "ASYNC_EXECUTION_REQUIRED" && !fixture.polls);
    for (const std::string mode : {"reject", "stop", "partial", "cancel"}) {
        fixture.reject = mode == "reject";
        fixture.Reset(mode == "partial");
        const auto started = Call(loader, "/tasks/batch/execute", Object({{"sql_text", query}, {"mode", "async"}}));
        const auto id = Get(started, "task_id");
        auto detail = [&] { return Call(loader, "/tasks/detail", Object({{"task_id", id}})); };
        auto wait = [&](auto ready) {
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!ready()) {
                if (std::chrono::steady_clock::now() >= limit) {
                    std::cerr << Encode(detail()) << '\n';
                    assert(false);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        };
        if (fixture.reject) {
            wait([&] { return Get(detail(), "status") == "failed"; });
            assert(detail()["error_stage"] == "sink_open" && !fixture.created && !fixture.polls);
            continue;
        }
        wait([&] { return fixture.idle >= 2; });
        const auto idle = detail();
        const auto& held = idle["result"]["window"];
        assert(held["watermark_ms"].GetInt64() == 299999 && held["active_groups"].GetInt() == 3);
        assert(!held["closed_rows"].GetInt() && held["acknowledged_batches"].GetInt() == 1);
        fixture.next = true;
        wait([&] { return fixture.writing.load(); });
        const int polls = fixture.polls;
        const auto blocked = detail();
        const auto& pending = blocked["result"]["window"];
        assert(pending["source_batches"].GetInt() == 2 && pending["acknowledged_batches"].GetInt() == 1);
        assert(pending["watermark_ms"].GetInt64() == 300000 && pending["unacknowledged_rows"].GetInt() == 1);
        assert(!pending["closed_rows"].GetInt());
        assert(fixture.polls == polls && fixture.acknowledged == 1 && fixture.released == 1);
        if (mode == "cancel") {
            Call(loader, "/tasks/cancel", Object({{"task_id", id}}));
        } else {
            fixture.resume = true;
            if (mode == "stop") {
                wait([&] { return fixture.acknowledged == 2; });
                Call(loader, "/scheduler/batch/stop",
                     Object({{"runtime_task_id", Get(started, "runtime_task_id")}, {"mode", "stop"}}));
            }
        }
        const auto status = mode == "stop" ? "stopped" : mode == "cancel" ? "cancelled" : "failed";
        wait([&] { return fixture.returned && Get(detail(), "status") == status; });
        const auto end = detail();
        const auto& window = end["result"]["window"];
        const auto& report = end["result"]["publication"];
        assert(window["watermark_ms"].GetInt64() == 300000 && window["source_batches"].GetInt() == 2);
        assert(fixture.fetched == 2 && fixture.released == 2);
        assert(window["acknowledged_batches"].GetInt() == fixture.acknowledged);
        if (mode != "stop") {
            assert(fixture.acknowledged == 1 && window["unacknowledged_rows"].GetInt() == 1);
            assert(!window["stopped_rows"].GetInt() && fixture.polls == polls);
            assert(report["confirmed_rows"].GetInt() == (fixture.partial ? 1 : 0));
            assert(report["unknown_rows"].GetInt() == (fixture.partial ? 1 : 2));
            if (fixture.partial) assert(end["error_stage"] == "sink_deliver");
            continue;
        }
        assert(window["closed_rows"].GetInt() == 2 && window["stopped_rows"].GetInt() == 1);
        assert(!window["unacknowledged_rows"].GetInt() && report["confirmed_rows"].GetInt() == 3);
        assert(fixture.output.size() == 2 && fixture.output[0]->num_rows() == 2 && fixture.output[1]->num_rows() == 1);
        const std::vector<std::vector<std::string>> expected = {
            {"a", "0", "300000", "watermark", "3", "2", "30", "15"},
            {"b", "0", "300000", "watermark", "1", "0", "null", "null"},
            {"a", "300000", "600000", "stopped", "2", "2", "12", "6"}};
        size_t index = 0;
        for (const auto& batch : fixture.output)
            for (int64_t row = 0; row < batch->num_rows(); ++row) {
                for (int col = 0; col < batch->num_columns(); ++col)
                    assert(batch->column(col)->GetScalar(row).ValueOrDie()->ToString() == expected[index][col]);
                ++index;
            }
    }

    fixture.Reset(false);
    fixture.next = true;
    fixture.resume = true;
    const auto pipeline_sql =
        query.substr(0, query.find(" INTO events.summary")) + " USING builtin.passthrough INTO events.summary";
    const auto started = Call(loader, "/tasks/batch/execute", Object({{"sql_text", pipeline_sql}, {"mode", "async"}}));
    const auto runtime_id = Get(started, "runtime_task_id");
    const auto task_id = Get(started, "task_id");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (fixture.acknowledged < 2 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(fixture.acknowledged == 2);
    Call(loader, "/scheduler/batch/stop", Object({{"runtime_task_id", runtime_id}, {"mode", "stop"}}));
    Json pipeline_detail;
    do {
        pipeline_detail = Call(loader, "/tasks/detail", Object({{"task_id", task_id}}));
        if (Get(pipeline_detail, "status") == "stopped") break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    assert(Get(pipeline_detail, "status") == "stopped");
    assert(pipeline_detail["result"]["window"]["transform"]["enabled"].GetBool());
    assert(pipeline_detail["result"]["window"]["transform_batches"].GetUint64() == 2);
    assert(fixture.output.size() == 2 && fixture.output[0]->num_rows() == 2 && fixture.output[1]->num_rows() == 1);
}

void CheckAggregateQuota(PluginLoader* loader, const std::string& root) {
    const char* libraries[]{CONFIG_CHANNEL_PLUGIN_PATH, BUILTIN_PLUGIN_PATH, CATALOG_PLUGIN_PATH,
                            SCHEDULER_PLUGIN_PATH};
    const std::string query = "SELECT SUM(x) AS x, AVG(y) AS y FROM dataframe.source";
    const std::string op = " USING resulttest.analysis";
    uint64_t prefix = 0, total = 0;
    for (int round = 0; round < 4; ++round) {
        const auto quota = round == 0 ? 65536 : round == 1 ? total - 1 : round == 2 ? prefix - 1 : 1;
        const auto path = root + "/quota" + std::to_string(round);
        std::filesystem::create_directories(path + "/frames");
        const auto config = "db_path=" + path + "/config.db";
        const auto catalog = "data_dir=" + path + "/frames;operator_db_path=" + path + "/catalog.db";
        const auto options = "result_dir=" + path + "/results;result_task_bytes=" + std::to_string(quota);
        const char* settings[]{config.c_str(), nullptr, catalog.c_str(), options.c_str()};
        Runtime runtime{loader};
        assert(!loader->Load(".", libraries, settings, 4) && !loader->StartAll());
        auto* channels = static_cast<IChannelRegistry*>(loader->First(IID_CHANNEL_REGISTRY));
        auto* registry = static_cast<IOperatorRegistry*>(loader->First(IID_OPERATOR_REGISTRY));
        auto* directory = static_cast<IOperatorCatalog*>(loader->First(IID_OPERATOR_CATALOG));
        auto* scheduler = static_cast<ISchedulerControlService*>(loader->First(IID_SCHEDULER_CONTROL_SERVICE));
        auto* store = static_cast<ITaskResultStore*>(loader->First(IID_TASK_RESULT_STORE));
        assert(!registry->Register("resulttest.analysis", [] { return new AnalysisFixture; }));
        assert(!directory->UpsertBatch({{"resulttest", "analysis", "cpp", "test", "analysis", "data"}}).failed_count);
        assert(!directory->SetActive("resulttest", "analysis", true));
        for (const auto* name : {"source", "target"}) {
            auto frame = std::make_shared<DataFrameChannel>("dataframe", name);
            DataFrame data;
            data.SetSchema(
                {{"x", DataType::INT64, 0, ""}, {"y", DataType::DOUBLE, 0, ""}, {"keycol", DataType::STRING, 0, ""}});
            data.AppendRow({int64_t(2), 1.5, std::string("a")});
            assert(!frame->Open() && !frame->Write(&data) && !channels->Register(name, frame));
        }
        const auto old = channels->Get("target");
        auto run = [&](const std::string& id, const std::string& sql, bool success) {
            std::string text;
#ifdef FLOWSQL_AGGREGATE_PROBE
            testing::Probe() = {};
#endif
            auto rc = scheduler->ExecuteBatch(Encode(Object({{"execution_id", id}, {"sql", sql}})).c_str(), &text);
            if ((rc == 0) != success) std::cerr << sql << " quota=" << quota << " " << text << '\n';
            assert((rc == 0) == success);
            return task_results::Parse(text);
        };
        if (round == 1) {
            run("first", query + " INTO dataframe.subtotal", true);
            run("second", "SELECT * FROM dataframe.subtotal" + op + " INTO dataframe.split", true);
        }
        auto result = run("direct", query + op + " INTO dataframe.target", round == 0);
        const auto& snapshots = result["results"];
        assert(snapshots.Size() == static_cast<unsigned>(3 - round));
        if (!round) {
            for (const auto& snapshot : snapshots.GetArray()) {
                auto id = Get(snapshot, "result_id");
                std::string manifest;
                assert(!store->Query(
                    "describe", Encode(Object({{"execution_id", "direct"}, {"result_id", id}})).c_str(), &manifest));
                auto description = task_results::Parse(manifest);
                total += manifest.size();
                for (const auto& data : description["datasets"].GetArray())
                    total +=
                        std::filesystem::file_size(path + "/results/" + id + "_" + Get(data, "dataset_id") + ".arrow");
                if (snapshot["stage_index"].GetInt() == 1) {
                    assert(description["datasets"].Size() == 3);
                    prefix = total;
                }
            }
#ifdef FLOWSQL_AGGREGATE_PROBE
            assert(static_cast<uint64_t>(testing::Probe().bytes) == total);
#endif
        } else {
            assert(channels->Get("target") == old);
#ifdef FLOWSQL_AGGREGATE_PROBE
            assert(testing::Probe().output.expired());
            assert(testing::Probe().aggregates == 1 && testing::Probe().operators == (round == 3 ? 0 : 1));
#endif
            if (round < 3) {
                assert(Get(result, "error_code") == "RESULT_CAPTURE_FAILED");
                assert(Get(result, "error").find(round == 1 ? "sql.final" : "resulttest.analysis") !=
                       std::string::npos);
            } else {
                assert(Get(result, "error").find("aggregate_budget: state") != std::string::npos);
                auto empty = run("empty",
                                 "SELECT keycol,COUNT(*) AS n FROM dataframe.source WHERE x<0 GROUP BY keycol" + op +
                                     " INTO dataframe.absent",
                                 false);
                assert(Get(empty, "error").find("aggregate_budget: result") != std::string::npos &&
                       !channels->Get("absent"));
#ifdef FLOWSQL_AGGREGATE_PROBE
                assert(testing::Probe().operators == 0 && testing::Probe().output.expired());
#endif
            }
        }
        registry->RemoveFactory("resulttest.analysis");
    }
}

int main() {
    char directory[] = "/tmp/flowsql_result_execution_XXXXXX";
    assert(mkdtemp(directory));
    const std::string root = directory;
    auto* loader = PluginLoader::Single();
    CheckPreviewIsolation(loader, root);
    CheckWindowExecution(loader, root);
    CheckAggregateQuota(loader, root);
    std::filesystem::create_directories(root + "/frames");
    std::ofstream(root + "/frames/lazy.csv") << "name\nvalue\n";
    const char* libraries[]{CONFIG_CHANNEL_PLUGIN_PATH, BUILTIN_PLUGIN_PATH, CATALOG_PLUGIN_PATH,
                            SCHEDULER_PLUGIN_PATH,      TASK_PLUGIN_PATH,    DATABASE_PLUGIN_PATH};
    const auto semantics = "db_path=" + root + "/semantics.db";
    const auto catalog = "data_dir=" + root + "/frames;operator_db_path=" + root + "/catalog.db";
    const auto scheduler =
        "batch_workers=2;stream_workers=1;result_task_bytes=67108864;result_dir=" + root + "/results";
    const auto task = "db_path=" + root + "/tasks.db";
    const auto database = "config_file=" + root + "/databases.yml";
    const char* options[]{semantics.c_str(), nullptr,      catalog.c_str(),
                          scheduler.c_str(), task.c_str(), database.c_str()};
    std::string task_id, result_id;
    {
        Runtime runtime{loader};
        assert(loader->Load(".", libraries, options, 6) == 0 && loader->StartAll() == 0);
        auto* channels = static_cast<IChannelRegistry*>(loader->First(IID_CHANNEL_REGISTRY));
        auto* registry = static_cast<IOperatorRegistry*>(loader->First(IID_OPERATOR_REGISTRY));
        auto* catalog_service = static_cast<IOperatorCatalog*>(loader->First(IID_OPERATOR_CATALOG));
        assert(channels && registry && catalog_service);
        assert(registry->Register("resulttest.analysis", [] {
            ++instances;
            return new AnalysisFixture;
        }) == 0);
        assert(registry->Register("resulttest.failure", [] { return new FailureFixture; }) == 0);
        assert(registry->Register("resulttest.slow", [] { return new CancellationFixture; }) == 0);
        assert(catalog_service->UpsertBatch({{"resulttest", "analysis", "cpp", "test", "test analysis", "data"}})
                   .failed_count == 0);
        assert(catalog_service->SetActive("resulttest", "analysis", true) == 0);
        assert(catalog_service->UpsertBatch({{"resulttest", "failure", "cpp", "test", "failure fixture", "data"}})
                   .failed_count == 0);
        assert(catalog_service->SetActive("resulttest", "failure", true) == 0);
        assert(catalog_service->UpsertBatch({{"resulttest", "slow", "cpp", "test", "controlled pause", "data"}})
                   .failed_count == 0);
        assert(catalog_service->SetActive("resulttest", "slow", true) == 0);
        assert(catalog_service->SetActive("builtin", "passthrough", true) == 0);
        auto source = std::make_shared<DataFrameChannel>("dataframe", "metrics");
        source->Open();
        DataFrame frame;
        frame.SetSchema({{"x", DataType::INT64, 0, ""}, {"y", DataType::DOUBLE, 0, ""}});
        for (int64_t i = 1; i <= 3; ++i) frame.AppendRow({i, double(i * 2)});
        assert(source->Write(&frame) == 0 && channels->Register("metrics", source) == 0);
        const std::string preview_sql =
            "SELECT * FROM dataframe.metrics WHERE x > 1 USING resulttest.analysis WHERE y > 0 INTO dataframe.preview";
        auto request = Object({{"sql_text", preview_sql}});
        request.AddMember("include_plan", true, request.GetAllocator());
        auto preview = Call(loader, "/tasks/sql/analyze", std::move(request));
        auto explained = Call(loader, "/tasks/sql/analyze", Object({{"sql_text", "EXPLAIN " + preview_sql}}));
        assert(explained["command_kind"] == "explain" && preview["command_kind"] == "execute");
        assert(preview["plans"] == explained["plans"] && preview["plans"].Size() == 1);
        const auto& stages = preview["plans"][0]["stages"];
        assert(stages.Size() == 5 && stages[0]["kind"] == "source" && stages[1]["kind"] == "filter");
        assert(stages[2]["kind"] == "operator" && stages[2]["name"] == "resulttest.analysis" &&
               stages[2]["fields"].IsNull());
        assert(stages[3]["kind"] == "filter" && stages[4]["kind"] == "output" && stages[4]["inputs"][0] == 3);
        assert(!instances && !channels->Get("preview") && !explained.HasMember("task_id"));
        auto script_preview =
            Object({{"sql_text", "SELECT * FROM dataframe.metrics; SELECT SUM(x) FROM dataframe.metrics"}});
        script_preview.AddMember("include_plan", true, script_preview.GetAllocator());
        auto multi = Call(loader, "/tasks/sql/analyze", std::move(script_preview));
        assert(multi["plans"].Size() == 2 && multi["plans"][1]["statement_index"].GetUint() == 1);
        assert(multi["plans"][1]["stages"][1]["kind"] == "aggregate");
        assert(stages[2]["location"] == "local" && stages[2]["materialization"] == "table");
        assert(multi["plans"][1]["stages"][1]["fields"][0]["type"] == "int64");
        auto lazy = Call(loader, "/tasks/sql/analyze", Object({{"sql_text", "EXPLAIN SELECT * FROM dataframe.lazy"}}));
        assert(lazy["plans"][0]["stages"][0]["fields"].IsNull());
        assert(dynamic_cast<IDataFrameMetadata*>(channels->Get("lazy").get())->DescribeMetadata().pending);
        auto bad =
            Object({{"sql_text", "SELECT * FROM dataframe.metrics; SELECT SUM(missing) FROM dataframe.metrics"}});
        bad.AddMember("include_plan", true, bad.GetAllocator());
        auto invalid_preview = Call(loader, "/tasks/sql/analyze", std::move(bad), error::BAD_REQUEST);
        assert(invalid_preview["sql_index"].GetInt() == 1 &&
               Get(invalid_preview, "error").find("missing") != std::string::npos);
        for (auto sql : {"SELECT missing FROM dataframe.metrics", "SELECT * FROM dataframe.metrics WHERE missing>3",
                         "SELECT * FROM dataframe.metrics USING resulttest.nonexistent"}) {
            Call(loader, "/tasks/sql/analyze", Object({{"sql_text", std::string("EXPLAIN ") + sql}}),
                 error::BAD_REQUEST);
        }
        assert(catalog_service->SetActive("resulttest", "analysis", false) == 0);
        Call(loader, "/tasks/sql/analyze", Object({{"sql_text", "EXPLAIN " + preview_sql}}), error::BAD_REQUEST);
        auto blocked = Call(loader, "/tasks/batch/execute", Object({{"sql_text", preview_sql}, {"mode", "sync"}}));
        assert(Get(blocked, "status") == "failed" && !instances);
        assert(catalog_service->SetActive("resulttest", "analysis", true) == 0);
        auto aggregate = Call(
            loader, "/tasks/batch/execute",
            Object(
                {{"sql_text",
                  "SELECT SUM(x) AS total, AVG(y) AS mean FROM dataframe.metrics WHERE x >= 2 INTO dataframe.totals"},
                 {"mode", "sync"}}));
        assert(Get(aggregate, "status") == "completed" && aggregate["results"].Size() == 1);
        auto saved = channels->Get("totals");
        DataFrame totals;
        assert(dynamic_cast<IDataFrameChannel*>(saved.get())->Read(&totals) == 0 && totals.RowCount() == 1);
        assert(totals.ToArrow()->column(0)->GetScalar(0).ValueOrDie()->ToString() == "5");
        assert(totals.ToArrow()->column(1)->GetScalar(0).ValueOrDie()->ToString() == "5");
        auto invalid = Call(loader, "/tasks/batch/execute",
                            Object({{"sql_text", "SELECT SUM(missing) FROM dataframe.metrics INTO dataframe.totals"},
                                    {"mode", "sync"}}));
        assert(Get(invalid, "status") == "failed" && channels->Get("totals") == saved);
        CheckFilterExecutionFailure(loader, channels);
        CheckInterruptedAggregation(loader, channels, &frame);
        auto rejected = Call(loader, "/tasks/batch/execute",
                             Object({{"sql_text",
                                      "SELECT SUM(x) AS x, AVG(y) AS y FROM dataframe.metrics USING resulttest.failure "
                                      "THEN builtin.passthrough INTO dataframe.totals"},
                                     {"mode", "sync"}}));
        assert(Get(rejected, "status") == "failed" && channels->Get("totals") == saved &&
               rejected["results"].Size() == 1);
        assert(Get(rejected, "error").find("resulttest.failure") != std::string::npos);
        auto aggregate_meta = Call(
            loader, "/tasks/results/describe",
            Object({{"task_id", Get(rejected, "task_id")}, {"result_id", Get(rejected["results"][0], "result_id")}}));
        assert(aggregate_meta["producer"] == "sql.aggregate" &&
               aggregate_meta["basis"]["source"] == "dataframe.metrics");
        assert(aggregate_meta["context"]["fields"][1]["operation"]["configuration"]["group_by"].IsArray());
        // Batch classification resolves all sources before execution. Overwrite the registered total (5) with 6.
        const auto script = Call(loader, "/tasks/batch/execute",
                                 Object({{"sql_text",
                                          "SELECT SUM(x) AS total FROM dataframe.metrics INTO dataframe.totals; "
                                          "SELECT MAX(total) AS largest FROM dataframe.totals"},
                                         {"mode", "async"}}));
        const auto script_id = Get(script, "task_id");
        Json script_detail;
        const auto script_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        do {
            script_detail = Call(loader, "/tasks/detail", Object({{"task_id", script_id}}));
            if (Get(script_detail, "status") == "completed") break;
            assert(Get(script_detail, "status") != "failed");
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        } while (std::chrono::steady_clock::now() < script_deadline);
        assert(Get(script_detail, "status") == "completed" && script_detail["results"].Size() == 2);
        auto first_id = Get(script_detail["results"][0], "result_id");
        auto second_id = Get(script_detail["results"][1], "result_id");
        assert(first_id != second_id);
        const auto replace = Call(loader, "/tasks/batch/execute",
                                  Object({{"mode", "sync"},
                                          {"sql_text",
                                           "SELECT x AS key_x,COUNT(*) AS n FROM dataframe.metrics WHERE x > 4 GROUP "
                                           "BY x INTO dataframe.totals"}}));
        assert(Get(replace, "status") == "completed");
        auto empty = Call(
            loader, "/tasks/results/describe",
            Object({{"task_id", Get(replace, "task_id")}, {"result_id", Get(replace["results"][0], "result_id")}}));
        const auto& dataset = empty["datasets"][0];
        assert(dataset["row_count"].GetInt64() == 0 && dataset["fields"].Size() == 2);
        assert(Get(dataset["fields"][0], "name") == "key_x" && Get(dataset["fields"][1], "arrow_type") == "int64");
        assert(Get(empty["basis"], "filter") == "x > 4" && Get(empty["basis"], "execution_location") == "local");
        assert(empty["context"]["fields"][1]["operation"]["configuration"]["group_by"].Size() == 1);
        for (const auto& id : {first_id, second_id}) {
            auto historical = Call(loader, "/tasks/results/read",
                                   Object({{"task_id", script_id}, {"result_id", id}, {"dataset_id", "primary"}}));
            assert(historical["total_rows"].GetUint64() == 1 && Get(historical["rows"][0][0], "value") == "6");
        }
        const auto sql =
            "SELECT * FROM dataframe.metrics USING resulttest.analysis WHERE x > 1 THEN builtin.passthrough INTO "
            "dataframe.output";
        auto submitted = Call(loader, "/tasks/batch/execute", Object({{"sql_text", sql}, {"mode", "sync"}}));
        task_id = Get(submitted, "task_id");
        assert(Get(submitted, "status") == "completed" && submitted["results"].Size() == 3 &&
               !submitted.HasMember("data"));
        result_id = Get(submitted["results"][0], "result_id");
        auto manifest =
            Call(loader, "/tasks/results/describe", Object({{"task_id", task_id}, {"result_id", result_id}}));
        assert(manifest["datasets"].Size() == 3 && manifest["views"].Size() == 1);
        auto page = Call(loader, "/tasks/results/read",
                         Object({{"task_id", task_id}, {"result_id", result_id}, {"dataset_id", "primary"}}));
        assert(page["total_rows"].GetUint64() == 3 && Get(page["rows"][0][0], "value") == "1");
        DataFrame output;
        assert(dynamic_cast<IDataFrameChannel*>(channels->Get("output").get())->Read(&output) == 0 &&
               output.RowCount() == 2);
        const auto final = Get(submitted["results"][2], "result_id");
        assert(Call(loader, "/tasks/results/read",
                    Object({{"task_id", task_id}, {"result_id", final}, {"dataset_id", "primary"}}))["total_rows"]
                   .GetUint64() == 2);
        auto failed = Call(
            loader, "/tasks/batch/execute",
            Object({{"sql_text", "SELECT * FROM dataframe.metrics USING resulttest.analysis THEN resulttest.failure"},
                    {"mode", "sync"}}));
        assert(Get(failed, "status") == "failed" && failed["results"].Size() == 1);
        assert(Call(loader, "/tasks/results/read",
                    Object({{"task_id", Get(failed, "task_id")},
                            {"result_id", Get(failed["results"][0], "result_id")},
                            {"dataset_id", "explained"}}))["rows"]
                   .Size() == 2);
        auto asynchronous = Call(
            loader, "/tasks/batch/execute",
            Object({{"sql_text", "SELECT * FROM dataframe.metrics USING resulttest.analysis"}, {"mode", "async"}}));
        const auto async_id = Get(asynchronous, "task_id");
        Json detail;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        do {
            detail = Call(loader, "/tasks/detail", Object({{"task_id", async_id}}));
            if (Get(detail, "status") == "completed") break;
            assert(Get(detail, "status") != "failed");
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        } while (std::chrono::steady_clock::now() < deadline);
        assert(Get(detail, "status") == "completed" && detail["results"].Size() == 2);
        auto cancel_slow_stage = [&](const std::string& statement) {
            slow_started = false;
            slow_released_by_probe = false;
            const auto cancelled =
                Call(loader, "/tasks/batch/execute", Object({{"sql_text", statement}, {"mode", "async"}}));
            const auto cancelled_id = Get(cancelled, "task_id");
            const auto cancel_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!slow_started && std::chrono::steady_clock::now() < cancel_deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            assert(slow_started && !cancelled_summary.expired());
            Call(loader, "/tasks/cancel", Object({{"task_id", cancelled_id}}));
            do {
                detail = Call(loader, "/tasks/detail", Object({{"task_id", cancelled_id}}));
                if (Get(detail, "status") == "cancelled") break;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            } while (std::chrono::steady_clock::now() < cancel_deadline);
            assert(Get(detail, "status") == "cancelled" && detail["results"].Size() == 1 && slow_released_by_probe);
        };
        cancel_slow_stage("SELECT * FROM dataframe.metrics USING resulttest.analysis THEN resulttest.slow");
        const auto previous = channels->Get("totals");
        cancel_slow_stage(
            "SELECT COUNT(*) AS n FROM dataframe.metrics USING resulttest.slow THEN builtin.passthrough INTO "
            "dataframe.totals");
        assert(cancelled_summary.expired() && channels->Get("totals") == previous);
        assert(detail["results"][0]["producer"] == "sql.aggregate");
        Call(loader, "/tasks/results/read",
             Object({{"task_id", async_id}, {"result_id", result_id}, {"dataset_id", "primary"}}), 404);
        auto* databases = static_cast<IDatabaseFactory*>(loader->First(IID_DATABASE_FACTORY));
        assert(databases && databases->AddChannel(("type=sqlite;name=test;path=" + root + "/source.db").c_str()) == 0);
        auto* db = databases->Get("sqlite", "test");
        assert(db->ExecuteSql("CREATE TABLE input(x INTEGER,y REAL)") == 0);
        assert(db->ExecuteSql("INSERT INTO input VALUES(1,2),(2,4),(3,6)") >= 0);
        auto compare = [&](const std::string& sql, bool native) {
            auto analysis = Call(loader, "/tasks/sql/analyze", Object({{"sql_text", "EXPLAIN " + sql}}));
            auto actual = Call(loader, "/tasks/batch/execute", Object({{"sql_text", sql}, {"mode", "sync"}}));
            assert(Get(actual, "status") == "completed");
            auto manifest = Call(
                loader, "/tasks/results/describe",
                Object({{"task_id", Get(actual, "task_id")}, {"result_id", Get(actual["results"][0], "result_id")}}));
            const auto& basis = manifest["basis"];
            const auto& plan = analysis["plans"][0];
            const auto& steps = plan["stages"];
            assert(plan["query_mode"] == basis["query_mode"] && steps[2]["location"] == basis["execution_location"]);
            assert(steps[0]["fields"][0]["name"] == "x" && steps[0]["fields"][0]["type"] == "INTEGER");
            assert(steps[1]["kind"] == "filter" && steps[2]["kind"] == "aggregate");
            if (native) {
                assert(steps[0]["transfer"] == "none" && steps[2]["transfer"] == "summary" &&
                       steps[2]["location"] == "source");
            } else {
                assert(steps[0]["transfer"] == "detail" && steps[2]["materialization"] == "state" &&
                       steps[2]["location"] == "local");
                assert(steps[2]["fields"][0]["unit"] == "unix_ms");
            }
        };
        compare("SELECT x, SUM(y) AS total FROM sqlite.test.input WHERE x > 0 GROUP BY x", true);
        compare(
            "SELECT window_start, window_end, window_status, COUNT(*) AS n FROM sqlite.test.input WHERE x > 0 WINDOW "
            "TUMBLING(x UNIT unix_ms, INTERVAL 1 SECOND)",
            false);
#ifdef FLOWSQL_AGGREGATE_PROBE
        auto* control = static_cast<ISchedulerControlService*>(loader->First(IID_SCHEDULER_CONTROL_SERVICE));
        auto probe = [&](const std::string& statement) {
            testing::Probe() = {};
            std::string response;
            assert(!control->ExecuteBatch(Encode(Object({{"sql", statement}})).c_str(), &response));
            return testing::Probe();
        };
        auto local = probe("SELECT x,AVG(y) AS m FROM dataframe.metrics GROUP BY x USING builtin.passthrough");
        assert(!local.queries && local.aggregates == 1 && local.operators == 1 && local.rows == 3 && local.shared &&
               local.output.expired());
        auto native = probe("SELECT AVG(y) AS m FROM sqlite.test.input USING builtin.passthrough");
        assert(native.queries == 1 && native.rows == 1 && !native.aggregates);
        auto finite = probe(
            "SELECT window_start,window_end,window_status,COUNT(*) AS n FROM sqlite.test.input WINDOW TUMBLING(x UNIT "
            "unix_ms, INTERVAL 1 SECOND) USING builtin.passthrough");
        assert(finite.queries == 1 && finite.aggregates == 1 && finite.rows == 1 && finite.shared &&
               finite.output.expired());
#endif
        auto run = [&](const std::string& query, const std::string& name) {
            auto actual = Call(loader, "/tasks/batch/execute",
                               Object({{"sql_text", query + " INTO dataframe." + name}, {"mode", "sync"}}));
            if (Get(actual, "status") != "completed") std::cerr << Encode(actual) << '\n';
            assert(Get(actual, "status") == "completed");
            DataFrame result;
            auto channel = channels->Get(name.c_str());
            assert(channel && !dynamic_cast<IDataFrameChannel*>(channel.get())->Read(&result));
            return result.ToArrow();
        };
        const std::string pass = " USING builtin.passthrough";
        const std::string window = " WINDOW TUMBLING(x UNIT unix_ms, INTERVAL 1 SECOND)";
        for (const auto* origin : {"dataframe.metrics", "sqlite.test.input"}) {
            const std::string query =
                std::string("SELECT window_start,window_end,window_status, AVG(y) AS mean FROM ") + origin +
                " WHERE x>1" + window;
            for (const auto* suffix : {" WATERMARK DELAY INTERVAL 0 SECOND", " INTO events.out"})
                Call(loader, "/tasks/sql/analyze", Object({{"sql_text", "EXPLAIN " + query + suffix}}),
                     error::BAD_REQUEST);
            const auto summary = run(query, "window_summary");
            const auto direct = run(query + pass, "window_direct");
            const auto split = run("SELECT * FROM dataframe.window_summary" + pass, "window_split");
            assert(direct->Equals(*summary, true) && direct->Equals(*split, true));
            assert(direct->schema()->field(0)->metadata()->Get("unit").ValueOrDie() == "unix_ms");
            assert(direct->num_rows() == 1 && direct->column(3)->GetScalar(0).ValueOrDie()->ToString() == "5");
        }
        const std::string grouped = "SELECT x, AVG(y) AS m FROM dataframe.metrics WHERE x>1 GROUP BY x";
        auto filtered = run(grouped + pass + " WHERE m>4 THEN builtin.passthrough", "filtered");
        assert(filtered->num_rows() == 1 && filtered->column(1)->GetScalar(0).ValueOrDie()->ToString() == "6");
        const auto zero =
            run("SELECT x,COUNT(*) AS n FROM dataframe.metrics WHERE x<0 GROUP BY x" + pass, "zero_groups");
        assert(!zero->num_rows() && zero->schema()->field(1)->name() == "n");
        const auto global =
            run("SELECT COUNT(*) AS n,AVG(y) AS m FROM dataframe.metrics WHERE x<0" + pass, "one_group");
        assert(global->num_rows() == 1 && global->column(1)->IsNull(0) &&
               global->column(0)->GetScalar(0).ValueOrDie()->ToString() == "0");
        auto sqlite = Call(
            loader, "/tasks/batch/execute",
            Object({{"sql_text", "SELECT * FROM sqlite.test.input USING resulttest.analysis INTO sqlite.test.saved"},
                    {"mode", "sync"}}));
        assert(Get(sqlite, "status") == "completed" && sqlite["results"].Size() == 2);
        assert(Call(loader, "/tasks/results/read",
                    Object({{"task_id", Get(sqlite, "task_id")},
                            {"result_id", Get(sqlite["results"][1], "result_id")},
                            {"dataset_id", "primary"}}))["total_rows"]
                   .GetUint64() == 3);
        const auto plain =
            Call(loader, "/tasks/batch/execute",
                 Object({{"sql_text", "SELECT * FROM sqlite.test.input INTO sqlite.test.plain"}, {"mode", "sync"}}));
        assert(Get(plain, "status") == "completed" && plain["results"].Size() == 1);
        assert(plain["result"]["publication"]["confirmed_rows"].GetUint64() == 3);
        const auto summary =
            Call(loader, "/tasks/batch/execute",
                 Object({{"sql_text", "SELECT * FROM sqlite.test.input INTO sqlite.test.brief WITH result='summary'"},
                         {"mode", "sync"}}));
        assert(Get(summary, "status") == "completed" && summary["results"].Empty());
        assert(summary["result"]["publication"]["fields"].Size() == 2);
        AssertWritten(db, "brief");
        assert(channels->Unregister("metrics") == 0 && channels->Unregister("output") == 0);
        assert(catalog_service->SetActive("resulttest", "analysis", false) == 0);
        assert(Call(loader, "/tasks/results/read",
                    Object({{"task_id", task_id}, {"result_id", result_id}, {"dataset_id", "primary"}}))["total_rows"]
                   .GetUint64() == 3);
        registry->RemoveFactory("resulttest.analysis");
        registry->RemoveFactory("resulttest.failure");
        registry->RemoveFactory("resulttest.slow");
    }
    {
        Runtime runtime{loader};
        assert(loader->Load(".", libraries, options, 6) == 0 && loader->StartAll() == 0);
        const auto history = Call(loader, "/tasks/detail", Object({{"task_id", task_id}}));
        assert(history["results"].Size() == 3);
        assert(Call(loader, "/tasks/results/read",
                    Object({{"task_id", task_id}, {"result_id", result_id}, {"dataset_id", "primary"}}))["rows"]
                   .Size() == 3);
    }
    {
        const auto constrained = scheduler + ";result_task_bytes=1";
        const char* constrained_options[]{semantics.c_str(),   nullptr,      catalog.c_str(),
                                          constrained.c_str(), task.c_str(), database.c_str()};
        Runtime runtime{loader};
        assert(loader->Load(".", libraries, constrained_options, 6) == 0 && loader->StartAll() == 0);
        auto* databases = static_cast<IDatabaseFactory*>(loader->First(IID_DATABASE_FACTORY));
        auto* db = databases->Get("sqlite", "test");
        assert(db);
        const auto failed =
            Call(loader, "/tasks/batch/execute",
                 Object({{"sql_text", "SELECT * FROM sqlite.test.input INTO sqlite.test.capture_failed"},
                         {"mode", "sync"}}));
        const auto detail = Call(loader, "/tasks/detail", Object({{"task_id", Get(failed, "task_id")}}));
        assert(Get(detail, "status") == "failed" && Get(detail, "error_code") == "RESULT_CAPTURE_FAILED");
        assert(Get(detail, "error_stage") == "result_capture" && detail["result_row_count"].GetInt64() == 3);
        assert(Get(detail, "result_target") == "sqlite.test.capture_failed" && detail["results"].Empty());
        AssertWritten(db, "capture_failed");
        const auto async_failed =
            Call(loader, "/tasks/batch/execute",
                 Object({{"sql_text", "SELECT * FROM sqlite.test.input INTO sqlite.test.capture_failed_async"},
                         {"mode", "async"}}));
        Json async_detail;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do {
            async_detail = Call(loader, "/tasks/detail", Object({{"task_id", Get(async_failed, "task_id")}}));
            if (Get(async_detail, "status") == "failed") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (std::chrono::steady_clock::now() < deadline);
        assert(Get(async_detail, "status") == "failed" && Get(async_detail, "error_code") == "RESULT_CAPTURE_FAILED");
        assert(async_detail["result_row_count"].GetInt64() == 3 && async_detail["results"].Empty());
        assert(Get(async_detail, "result_target") == "sqlite.test.capture_failed_async");
        AssertWritten(db, "capture_failed_async");
    }
    {
        const auto expiring =
            "batch_workers=1;stream_workers=1;result_task_bytes=67108864;result_retention_ms=200;result_dir=" + root +
            "/expiry";
        const char* expiring_options[]{semantics.c_str(), nullptr,      catalog.c_str(),
                                       expiring.c_str(),  task.c_str(), database.c_str()};
        Runtime runtime{loader};
        assert(loader->Load(".", libraries, expiring_options, 6) == 0 && loader->StartAll() == 0);
        const auto completed = Call(loader, "/tasks/batch/execute",
                                    Object({{"sql_text", "SELECT * FROM sqlite.test.input"}, {"mode", "sync"}}));
        assert(Get(completed, "status") == "completed" && completed["results"].Size() == 1);
        const auto result = Get(completed["results"][0], "result_id");
        const auto path = root + "/expiry/" + result + "_primary.arrow";
        assert(std::filesystem::exists(path));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::filesystem::exists(path) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        assert(!std::filesystem::exists(path));  // Timer cleanup, without a read triggering it.
        Call(loader, "/tasks/results/read",
             Object({{"task_id", Get(completed, "task_id")}, {"result_id", result}, {"dataset_id", "primary"}}), 410);
    }
    std::filesystem::remove_all(root);
    std::cout << "PASS: actual Scheduler/Task, C++ analysis, sync/async, stage filters, SQLite, retired producer and "
                 "restart\n";
}
