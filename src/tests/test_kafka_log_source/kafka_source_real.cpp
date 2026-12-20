// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <channels/kafka/kafka_store.h>
#include <channels/kafka/kafka_structured.h>
#include <common/error_code.h>
#include <framework/core/dataframe.h>
#include <framework/core/sql_aggregation.h>
#include <framework/core/sql_parser.h>
#include <framework/interfaces/iblock_stream_acknowledgement.h>
#include <framework/interfaces/iblock_stream_reader.h>
#include <framework/interfaces/iblock_transform_operator.h>
#include <framework/interfaces/ichannel_registry.h>
#include <framework/interfaces/idatabase_atomic_target.h>
#include <framework/interfaces/idatabase_factory.h>
#include <framework/interfaces/idataframe_channel.h>
#include <framework/interfaces/irouter_handle.h>
#include <librdkafka/rdkafka.h>
#include <spawn.h>
#include <sys/wait.h>
#include <tests/common/test_environment.h>
#include <chrono>
#include <common/loader.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>
using namespace flowsql;
using namespace flowsql::channels::kafka;
using Clock = std::chrono::steady_clock;
namespace {
// Keep Kafka CreateTime within retention for replay. The JSON event times remain fixed.
const int64_t kMessageTimeMs =
    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
void Check(bool value, const char* stage) {
    if (!value) throw std::runtime_error(stage);
}
Json ReadJson(const std::string& path) {
    std::ifstream input(path);
    Check(bool(input), "private_plan_missing");
    return Parse(std::string((std::istreambuf_iterator<char>(input)), {}));
}
void Set(rd_kafka_conf_t* conf, const char* key, const std::string& value) {
    char error[512];
    Check(rd_kafka_conf_set(conf, key, value.c_str(), error, sizeof(error)) == RD_KAFKA_CONF_OK, "fixture_config");
}
// The fixture's plaintext admin identity owns only this run's derived Topics/groups.
class Broker {
 public:
    static void Delivery(rd_kafka_t*, const rd_kafka_message_t* message, void*) {
        *static_cast<rd_kafka_resp_err_t*>(message->_private) = message->err;
    }
    explicit Broker(const rapidjson::Value& plaintext) {
        auto* conf = rd_kafka_conf_new();
        servers_ = plaintext["connection"]["bootstrap_servers"][0].GetString();
        Set(conf, "bootstrap.servers", servers_);
        Set(conf, "log_level", "0");
        Set(conf, "message.timeout.ms", "5000");
        Set(conf, "allow.auto.create.topics", "false");
        rd_kafka_conf_set_dr_msg_cb(conf, Delivery);
        char error[512];
        producer_ = rd_kafka_new(RD_KAFKA_PRODUCER, conf, error, sizeof(error));
        Check(producer_, "fixture_producer");
    }
    ~Broker() {
        for (const auto& topic : topics_) {
            auto* item = rd_kafka_DeleteTopic_new(topic.c_str());
            auto* queue = rd_kafka_queue_new(producer_);
            rd_kafka_DeleteTopics(producer_, &item, 1, nullptr, queue);
            auto* event = rd_kafka_queue_poll(queue, 5000);
            if (event) rd_kafka_event_destroy(event);
            rd_kafka_queue_destroy(queue);
            rd_kafka_DeleteTopic_destroy(item);
        }
        rd_kafka_destroy(producer_);
    }
    void Topic(const std::string& name, int partitions = 2) {
        char error[512];
        auto* item = rd_kafka_NewTopic_new(name.c_str(), partitions, 1, error, sizeof(error));
        Check(item, "fixture_topic_config");
        auto* queue = rd_kafka_queue_new(producer_);
        rd_kafka_CreateTopics(producer_, &item, 1, nullptr, queue);
        auto* event = rd_kafka_queue_poll(queue, 10000);
        bool ok = event && !rd_kafka_event_error(event);
        if (ok) {
            size_t count;
            auto** results = rd_kafka_CreateTopics_result_topics(rd_kafka_event_CreateTopics_result(event), &count);
            ok = count == 1 && !rd_kafka_topic_result_error(results[0]);
        }
        if (event) rd_kafka_event_destroy(event);
        rd_kafka_queue_destroy(queue);
        rd_kafka_NewTopic_destroy(item);
        Check(ok, "fixture_create_topic");
        topics_.push_back(name);
    }
    void Produce(const std::string& topic, int partition, const std::string& value, bool tombstone = false) {
        const char key[] = {'k', '\0', 'x'};
        delivery_ = RD_KAFKA_RESP_ERR__IN_PROGRESS;
        Check(rd_kafka_producev(
                  producer_, RD_KAFKA_V_TOPIC(topic.c_str()), RD_KAFKA_V_PARTITION(partition),
                  RD_KAFKA_V_MSGFLAGS(RD_KAFKA_MSG_F_COPY),
                  RD_KAFKA_V_VALUE(tombstone ? nullptr : const_cast<char*>(value.data()), tombstone ? 0 : value.size()),
                  RD_KAFKA_V_KEY(key, sizeof(key)), RD_KAFKA_V_TIMESTAMP(kMessageTimeMs), RD_KAFKA_V_OPAQUE(&delivery_),
                  RD_KAFKA_V_END) == 0,
              "fixture_produce");
        const int flush = rd_kafka_flush(producer_, 6000);
        if (flush != 0 || delivery_ != RD_KAFKA_RESP_ERR_NO_ERROR) {
            std::cerr << "fixture_delivery_error=" << rd_kafka_err2name(delivery_) << '\n';
            rd_kafka_purge(producer_, RD_KAFKA_PURGE_F_QUEUE | RD_KAFKA_PURGE_F_INFLIGHT);
            rd_kafka_poll(producer_, 0);
            Check(false, "fixture_delivery");
        }
    }
    // A killed process cannot leave its group. Wait for the broker to fence that
    // member before testing a new exclusive owner under the same group identity.
    void WaitForDeparture(const std::string& group) {
        const auto deadline = Clock::now() + std::chrono::seconds(55);
        while (Clock::now() < deadline) {
            const rd_kafka_group_list* list = nullptr;
            Check(rd_kafka_list_groups(producer_, group.c_str(), &list, 3000) == 0, "describe_group");
            bool empty = list->group_cnt == 1 && !list->groups[0].err && !list->groups[0].member_cnt;
            rd_kafka_group_list_destroy(list);
            if (empty) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        Check(false, "crashed_member_still_assigned");
    }
    int64_t Committed(const std::string& topic, const std::string& group, int partition) {
        auto* conf = rd_kafka_conf_new();
        Set(conf, "bootstrap.servers", servers_);
        Set(conf, "group.id", group);
        Set(conf, "log_level", "0");
        char error[512];
        auto* consumer = rd_kafka_new(RD_KAFKA_CONSUMER, conf, error, sizeof(error));
        Check(consumer, "fixture_offset_client");
        auto* list = rd_kafka_topic_partition_list_new(1);
        rd_kafka_topic_partition_list_add(list, topic.c_str(), partition);
        int rc = rd_kafka_committed(consumer, list, 5000);
        int64_t offset = list->elems[0].offset;
        rd_kafka_topic_partition_list_destroy(list);
        rd_kafka_destroy(consumer);
        Check(!rc, "fixture_query_offsets");
        return offset;
    }
    bool Exists(const std::string& name) {
        const rd_kafka_metadata_t* metadata = nullptr;
        Check(rd_kafka_metadata(producer_, 1, nullptr, &metadata, 5000) == 0, "fixture_metadata");
        bool found = false;
        for (int i = 0; i < metadata->topic_cnt; ++i) found |= name == metadata->topics[i].topic;
        rd_kafka_metadata_destroy(metadata);
        return found;
    }

 private:
    rd_kafka_t* producer_ = nullptr;
    rd_kafka_resp_err_t delivery_ = RD_KAFKA_RESP_ERR__IN_PROGRESS;
    std::string servers_;
    std::vector<std::string> topics_;
};
// Test-only analysis provider: preserve schema/data, stop on positive rows, or fail on request.
class Collector final : public IBlockTransformOperator {
    class Task final : public IBlockTransformTask {
     public:
        explicit Task(bool fail) : fail_(fail) {}
        int Open(std::shared_ptr<arrow::Schema> input, std::shared_ptr<arrow::Schema>* output) override {
            if (!input || input->GetFieldIndex("value") < 0 || input->GetFieldIndex("__kafka_offset") < 0) return -1;
            *output = input;
            return 0;
        }
        int ProcessBlock(const std::shared_ptr<arrow::RecordBatch>& input, int64_t timestamp,
                         std::vector<BlockTransformOutput>* outputs) override {
            if (fail_) return -1;
            if (!input->num_rows()) return 0;
            outputs->push_back({input, timestamp});
            return 1;
        }
        int Flush(std::vector<BlockTransformOutput>*) override { return 0; }
        void Cancel() override {}
        std::string LastError() const override { return "requested fixture failure"; }

     private:
        bool fail_;
    };

 public:
    std::string Category() const override { return "test"; }
    std::string Name() const override { return "kafka_collect"; }
    std::string Description() const override { return "Kafka acceptance fixture"; }
    int CreateTask(const BlockTransformTaskConfig& config, IBlockTransformTask** output) override {
        auto params = Parse(config.with_params_json ? config.with_params_json : "{}");
        *output = new Task(Text(params, "fail") == "yes");
        return 0;
    }
    void ReleaseTask(IBlockTransformTask* task) override { delete task; }
};
class Runtime {
 public:
    Runtime(const rapidjson::Value& profile, const std::string& workspace, bool reopen = false, bool database = false) {
        auto root = std::filesystem::path(workspace);
        std::ofstream(root / "key", std::ios::binary).write("12345678901234567890123456789012", 32);
        auto options = Parse("{}");
        auto& a = options.GetAllocator();
        String(options, "db_path", (root / "kafka.db").string(), a);
        String(options, "master_key_file", (root / "key").string(), a);
        String(options, "runtime_directory", (root / "runtime").string(), a);
        rapidjson::Value aliases;
        aliases.CopyFrom(profile["files"], a);
        options.AddMember("files", aliases, a);
        if (Text(profile["connection"], "sasl_mechanism") == "GSSAPI") {
            auto path = std::filesystem::path(Text(profile["files"], "keytab")).parent_path() / "krb5.conf";
            setenv("KRB5_CONFIG", path.c_str(), 1);
        }
        const auto kafka = Encode(options);
        const auto catalog =
            "data_dir=" + (root / "dataframes").string() + ";operator_db_path=" + (root / "operators.db").string();
        const auto task = "db_path=" + (root / "tasks.db").string();
        auto db = "type=sqlite;name=work;path=" + (root / "windows.db").string();
        if (database) {
            for (const std::string type : {"mysql", "postgres"}) {
                auto parameters = test::DriverParameters(type);
                auto variable = "FLOWSQL_WINDOW_" + type;
                Check(setenv(variable.c_str(), parameters.at("password").c_str(), 1) == 0, "database_config");
                parameters["password"] = "${" + variable + "}";
                db += "|type=" + type + ";name=work";
                for (const auto& [key, value] : parameters) db += ";" + key + "=" + value;
            }
        }
        const char* libraries[] = {"libflowsql_config_channel.so", "libflowsql_kafka.so",     "libflowsql_builtin.so",
                                   "libflowsql_catalog.so",        "libflowsql_scheduler.so", "libflowsql_task.so",
                                   "libflowsql_database.so"};
        const std::string semantics_option = "db_path=" + (root / "semantics.db").string();
        const std::string scheduler = "stream_workers=1;batch_workers=1;result_dir=" + (root / "results").string();
        const char* configs[] = {semantics_option.c_str(), kafka.c_str(), nullptr,   catalog.c_str(),
                                 scheduler.c_str(),        task.c_str(),  db.c_str()};
        loader->Regist(IID_BLOCK_TRANSFORM_OPERATOR, &collector_);
        Check(loader->Load(get_absolute_process_path(), libraries, configs, database ? 7 : 6) == 0, "runtime_load");
        loaded_ = true;
        Check(loader->StartAll() == 0, "runtime_start");
        auto connection = Parse(Encode(profile["connection"]));
        if (!reopen) Call("/channels/kafka/connections/add", connection);
        factory = static_cast<IBlockStreamReaderFactory*>(loader->First(IID_BLOCK_STREAM_READER_FACTORY));
        Check(factory, "reader_factory_missing");
    }
    ~Runtime() {
        if (loaded_) {
            loader->StopAll();
            loader->Unload();
        }
    }
    Json Call(const std::string& path, const rapidjson::Value& request, int expected = error::OK) {
        fnRouterHandler handler;
        loader->Traverse(IID_ROUTER_HANDLE, [&](void* p) {
            static_cast<IRouterHandle*>(p)->EnumRoutes([&](const RouteItem& item) {
                if (item.method == "POST" && item.uri == path) handler = item.handler;
            });
            return handler ? -1 : 0;
        });
        Check(bool(handler), "route_missing");
        std::string response;
        int rc = handler(path, Encode(request), response);
        if (rc != expected) std::cerr << "route=" << path << " rc=" << rc << "\n";
        Check(rc == expected, "route_status");
        return Parse(response);
    }
    void Add(const std::string& name, const std::string& topic, const std::string& group,
             const char* policy = "after_success", unsigned limit = 1048576, const char* connection = "real") {
        auto request = Parse(
            R"({"name":"source","connection_name":"real","role":"source","topic":"events","consumer_group":"group","payload_kind":"structured","payload_options":{"source":{"encoding":"json","entity":"metrics","max_batch_rows":1,"fields":[{"name":"value","path":"/v","type":"int64","nullable":false,"unit":"bytes"},{"name":"time_ms","path":"/t","type":"int64","nullable":true,"unit":"unix_ms"}]}}})");
        auto& a = request.GetAllocator();
        String(request, "name", name, a);
        String(request, "connection_name", connection, a);
        String(request, "topic", topic, a);
        String(request, "consumer_group", group, a);
        auto& source = request["payload_options"]["source"];
        String(source, "commit_policy", policy, a);
        source.AddMember("max_message_bytes", limit, a);
        Call("/channels/kafka/channels/add", request);
    }
    IBlockStreamReaderFactory* factory = nullptr;
    PluginLoader* loader = PluginLoader::Single();

 private:
    Collector collector_;
    bool loaded_ = false;
};
class Reader {
 public:
    Reader(Runtime& runtime, const char* name) : factory_(runtime.factory) {
        BlockStreamReaderConfig config;
        config.source_category = "kafka";
        config.source_name = name;
        config.task_id = "acceptance";
        config.pushed_filter_plan_json = R"({"version":1,"root":null})";
        Check(factory_->CreateReader(config, &reader_) == 0 && reader_, "create_reader");
        Check(reader_->IsOpened(), "factory_open_reader");
    }
    ~Reader() { factory_->ReleaseReader(reader_); }
    IBlockStreamChannel* operator->() { return reader_; }
    BlockPollEvent Next(int seconds = 15) {
        auto deadline = Clock::now() + std::chrono::seconds(seconds);
        BlockPollEvent result;
        do {
            result = reader_->PollBlock(100);
        } while (result.kind == BlockPollEvent::kTimeout && Clock::now() < deadline);
        return result;
    }
    void Ack(const BlockPollEvent& event) {
        auto* ack = dynamic_cast<IBlockStreamAcknowledgement*>(reader_);
        Check(ack && ack->AcknowledgeBlock(event.batch) == 0, "acknowledge");
        Check(reader_->ReleaseBlock(event.batch) == 0, "release");
    }

 private:
    IBlockStreamReaderFactory* factory_;
    IBlockStreamChannel* reader_ = nullptr;
};
std::pair<int32_t, int64_t> Identity(const BlockPollEvent& event) {
    if (event.kind != BlockPollEvent::kData) std::cerr << "poll_kind=" << event.kind << " error=" << event.err << '\n';
    Check(event.kind == BlockPollEvent::kData && event.batch->num_rows() == 1, "expected_data");
    auto batch = event.batch;
    Check(batch->schema()->field(1)->metadata()->Get("unit").ValueOrDie() == "unix_ms", "time_unit");
    auto key = std::static_pointer_cast<arrow::BinaryArray>(batch->GetColumnByName("__kafka_key"));
    Check(key->GetString(0) == std::string("k\0x", 3), "binary_key");
    Check(std::static_pointer_cast<arrow::Int64Array>(batch->GetColumnByName("__kafka_timestamp_ms"))->Value(0) ==
              kMessageTimeMs,
          "message_time");
    return {std::static_pointer_cast<arrow::Int32Array>(batch->GetColumnByName("__kafka_partition"))->Value(0),
            std::static_pointer_cast<arrow::Int64Array>(batch->GetColumnByName("__kafka_offset"))->Value(0)};
}
void Sql(Runtime& runtime, Broker& broker, const std::string& topic, const std::string& group) {
    broker.Topic(topic, 1);
    broker.Produce(topic, 0, R"({"v":-1})");
    broker.Produce(topic, 0, R"({"v":42,"t":1700000000000})");
    runtime.Add("analysis", topic, group);
    const auto sql =
        "SELECT * FROM kafka.analysis WHERE value > 0 USING test.kafka_collect INTO dataframe.kafka_result";
    auto request = Parse("{}");
    auto& a = request.GetAllocator();
    String(request, "sql_text", sql, a);
    String(request, "mode", "sync", a);
    auto rejected = runtime.Call("/tasks/batch/execute", request, error::BAD_REQUEST);
    Check(Text(rejected, "error_code") == "ASYNC_EXECUTION_REQUIRED", "sync_source_rejected");
    String(request, "mode", "async", a);
    auto started = runtime.Call("/tasks/batch/execute", request);
    auto identity = Parse("{}");
    String(identity, "runtime_task_id", Text(started, "runtime_task_id"), identity.GetAllocator());
    auto deadline = Clock::now() + std::chrono::seconds(20);
    std::string status;
    do {
        auto result = runtime.Call("/scheduler/batch/status", identity);
        status = Text(result, "status");
        if (status == "failed") std::cerr << Encode(result) << "\n";
        if (status == "completed" || status == "failed" || status == "stopped") break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    } while (Clock::now() < deadline);
    Check(status == "completed" || status == "stopped", "sql_completion");
    auto* registry = static_cast<IChannelRegistry*>(runtime.loader->First(IID_CHANNEL_REGISTRY));
    Check(registry, "result_registry");
    {
        auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("kafka_result"));
        Check(bool(output), "result_channel");
        DataFrame result;
        Check(output->Read(&result) == 0 && result.RowCount() == 1, "sql_filtered_rows");
        auto values = std::static_pointer_cast<arrow::Int64Array>(result.ToArrow()->GetColumnByName("value"));
        Check(values->Value(0) == 42, "sql_result_value");
    }
    Check(broker.Committed(topic, group, 0) == 2, "sql_success_offsets");
    // A real processing failure must leave its own group at the beginning.
    runtime.Add("failed_analysis", topic, group + "_failed");
    auto submit = Parse("{}");
    String(submit, "runtime_task_id", "intentional-failure", submit.GetAllocator());
    String(submit, "sql_text",
           "SELECT * FROM kafka.failed_analysis USING test.kafka_collect WITH fail=yes INTO dataframe.failed_result",
           submit.GetAllocator());
    runtime.Call("/scheduler/batch/submit", submit);
    auto failed = Parse(R"({"runtime_task_id":"intentional-failure"})");
    deadline = Clock::now() + std::chrono::seconds(20);
    do {
        auto result = runtime.Call("/scheduler/batch/status", failed);
        status = Text(result, "status");
        if (status == "failed") break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    } while (Clock::now() < deadline);
    Check(status == "failed" && broker.Committed(topic, group + "_failed", 0) == RD_KAFKA_OFFSET_INVALID,
          "sql_failure_offsets");
    {
        Reader replay(runtime, "failed_analysis");
        auto event = replay.Next();
        Check(Identity(event).second == 0, "sql_failed_replay");
    }
    std::cout << "PASS: real Kafka async SQL, residual filter, DataFrame, successful offsets and failure replay\n";
}
void ContinuousTransfer(Runtime& runtime, Broker& broker, const std::string& topic, const std::string& group) {
    broker.Topic(topic, 1);
    broker.Produce(topic, 0, R"({"v":7})");
    for (const std::string mode : {"cancel", "stop"}) {
        const auto name = "raw_" + mode;
        runtime.Add(name, topic, group + mode);
        auto submit = Parse("{}");
        String(submit, "runtime_task_id", name, submit.GetAllocator());
        String(submit, "sql_text", "SELECT * FROM kafka." + name + " INTO dataframe." + name, submit.GetAllocator());
        runtime.Call("/scheduler/batch/submit", submit);
        auto identity = Parse("{}");
        String(identity, "runtime_task_id", name, identity.GetAllocator());
        auto deadline = Clock::now() + std::chrono::seconds(15);
        while (broker.Committed(topic, group + mode, 0) != 1 && Clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        Check(broker.Committed(topic, group + mode, 0) == 1, "raw_transfer_processed");
        String(identity, "mode", mode, identity.GetAllocator());
        runtime.Call("/scheduler/batch/stop", identity);
        deadline = Clock::now() + std::chrono::seconds(2);
        std::string status;
        do {
            auto result = runtime.Call("/scheduler/batch/status", identity);
            status = Text(result, "status");
            if (status == "cancelled" || status == "stopped") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (Clock::now() < deadline);
        if (status != "cancelled" && status != "stopped") {
            std::cerr << "FAIL: continuous transfer did not stop within budget\n" << std::flush;
            std::_Exit(1);  // Avoid a stuck worker masking the failure during runtime teardown.
        }
        auto* registry = static_cast<IChannelRegistry*>(runtime.loader->First(IID_CHANNEL_REGISTRY));
        Check(bool(registry->Get(name.c_str())) == (mode == "stop"), "raw_transfer_publication");
        // Reader lease was released at the terminal state.
        { Reader released(runtime, name.c_str()); }
    }
    std::cout << "PASS: real continuous transfer cancel/stop, result publication and released leases\n";
}
// A second client reads the actual result log from offset zero, independently of publication counters.
std::vector<Json> ReadWindows(const std::string& servers, const std::string& topic, const std::string& group) {
    auto* conf = rd_kafka_conf_new();
    Set(conf, "bootstrap.servers", servers);
    Set(conf, "group.id", group);
    Set(conf, "enable.auto.commit", "false");
    Set(conf, "enable.auto.offset.store", "false");
    Set(conf, "allow.auto.create.topics", "false");
    Set(conf, "log_level", "0");
    char err[512];
    std::unique_ptr<rd_kafka_t, decltype(&rd_kafka_destroy)> client(
        rd_kafka_new(RD_KAFKA_CONSUMER, conf, err, sizeof(err)), rd_kafka_destroy);
    Check(bool(client), "window_audit_client");
    rd_kafka_poll_set_consumer(client.get());
    int64_t low, high;
    Check(!rd_kafka_query_watermark_offsets(client.get(), topic.c_str(), 0, &low, &high, 5000) && low == 0,
          "window_log_range");
    auto* list = rd_kafka_topic_partition_list_new(1);
    rd_kafka_topic_partition_list_add(list, topic.c_str(), 0)->offset = 0;
    int rc = rd_kafka_assign(client.get(), list);
    rd_kafka_topic_partition_list_destroy(list);
    Check(!rc, "window_audit_assign");
    std::vector<Json> values;
    auto until = Clock::now() + std::chrono::seconds(10);
    while (int64_t(values.size()) < high && Clock::now() < until) {
        std::unique_ptr<rd_kafka_message_t, decltype(&rd_kafka_message_destroy)> message(
            rd_kafka_consumer_poll(client.get(), 100), rd_kafka_message_destroy);
        if (!message) continue;
        Check(!message->err && message->key && message->payload, "window_audit_message");
        auto row = Parse(std::string(static_cast<char*>(message->payload), message->len));
        Check(row["entity"] == "app_5min" && row["record_kind"] == "event" && row["revision"].IsNull() &&
                  row["result_id"].Size() == 2 && row["envelope_version"].GetInt() == 1,
              "window_event");
        Check(row["result_id"][0]["value"] == row["data"]["app"] &&
                  row["result_id"][1]["value"] == row["data"]["window_start"],
              "window_result_key");
        values.push_back(std::move(row));
    }
    Check(int64_t(values.size()) == high, "window_log_count");
    rd_kafka_consumer_close(client.get());
    return values;
}

Json WindowSource() {
    return Parse(
        R"({"name":"requests","connection_name":"real","role":"source","payload_kind":"structured","payload_options":{"source":{"encoding":"json","entity":"requests","max_batch_rows":1,"fields":[{"name":"ts","path":"/ts","type":"int64","nullable":false},{"name":"app","path":"/app","type":"utf8","nullable":false},{"name":"ms","path":"/ms","type":"int64","nullable":true,"unit":"ms"}]}}})");
}
Json WindowSink() {
    return Parse(
        R"({"connection_name":"real","role":"sink","payload_kind":"structured","payload_options":{"sink":{"encoding":"json","entity":"app_5min","schema_version":1,"record_kind":"event","key_fields":["app","window_start"]}}})");
}
void Windows(Runtime& runtime, Broker& broker, const std::string& topic, const std::string& group,
             const std::string& servers, bool database) {
    const auto output = topic + "_out";
    broker.Topic(topic, 2);
    broker.Topic(output, 1);
    auto source = WindowSource();
    String(source, "topic", topic, source.GetAllocator());
    std::vector<std::string> sources{"requests", "replay", "failure", "occupied", "rebalance"};
    if (database)
        sources.insert(sources.end(),
                       {"sqlite_input", "mysql_input", "postgres_input", "rollback_input", "slow_input"});
    for (const auto& name : sources) {
        String(source, "name", name, source.GetAllocator());
        String(source, "consumer_group", group + name, source.GetAllocator());
        String(source["payload_options"]["source"], "commit_policy", name == "replay" ? "none" : "after_success",
               source.GetAllocator());
        runtime.Call("/channels/kafka/channels/add", source);
    }
    auto sink = WindowSink();
    for (std::string name : {"results", "loop", "small"}) {
        String(sink, "name", name, sink.GetAllocator());
        String(sink, "topic", name == "loop" ? topic : output, sink.GetAllocator());
        if (name == "small") sink["payload_options"]["sink"].AddMember("max_message_bytes", 1024, sink.GetAllocator());
        runtime.Call("/channels/kafka/channels/add", sink);
    }
    const std::string projection =
        "SELECT app, window_start, window_end, window_status, COUNT(*) AS n, COUNT(ms) AS valid_n, SUM(ms) AS "
        "total_ms, AVG(ms) AS avg_ms FROM ";
    const std::string suffix =
        " WHERE ms IS NULL OR ms >= 0 GROUP BY app WINDOW TUMBLING(ts UNIT unix_ms, INTERVAL 5 MINUTE)";
    auto classification = Parse(R"({"require_continuous":true})");
    auto& alloc = classification.GetAllocator();
    String(classification, "sql",
           projection + "kafka.requests" + suffix + " WATERMARK DELAY INTERVAL 0 SECOND INTO kafka.results", alloc);
    auto current = runtime.Call("/scheduler/sql/classify", classification);
    current.AddMember("evidence", rapidjson::Value(rapidjson::kObjectType), current.GetAllocator());
    classification.AddMember("previous_run", current.Move(), alloc);
    Check(Text(runtime.Call("/scheduler/sql/classify", classification), "recovery_reason").find("窗口") !=
              std::string::npos,
          "window_no_resume");
    auto submit = [&](const std::string& name, const std::string& target, bool sync = false) {
        auto req = Parse("{}");
        String(req, "sql_text",
               projection + "kafka." + name + suffix + " WATERMARK DELAY INTERVAL 0 SECOND INTO " +
                   (target.find('.') == std::string::npos ? "kafka." + target : target),
               req.GetAllocator());
        String(req, "mode", sync ? "sync" : "async", req.GetAllocator());
        auto reply = runtime.Call("/tasks/batch/execute", req, sync ? error::BAD_REQUEST : error::OK);
        if (sync)
            Check(reply["error_code"] == "ASYNC_EXECUTION_REQUIRED" && !reply.HasMember("task_id"), "window_sync");
        return reply;
    };
    auto wait = [&](const Json& task, const std::string& state, auto ready, Reader* peer = nullptr) {
        auto req = Parse("{}");
        String(req, "task_id", Text(task, "task_id"), req.GetAllocator());
        auto deadline = Clock::now() + std::chrono::seconds(20);
        do {
            if (peer) {
                auto event = (*peer)->PollBlock(20);
                if (event.kind == BlockPollEvent::kData)
                    peer->Ack(event);
                else
                    Check(event.kind == BlockPollEvent::kTimeout, "peer_poll");
            }
            auto detail = runtime.Call("/tasks/detail", req);
            if (detail["status"] == state.c_str() && detail.HasMember("result") &&
                detail["result"].HasMember("window")) {
                const auto& w = detail["result"]["window"];
                const auto& p = detail["result"]["publication"];
                Check(
                    p["confirmed_rows"] == detail["rows_affected"] &&
                        w["closed_rows"].GetUint64() + w["stopped_rows"].GetUint64() == p["confirmed_rows"].GetUint64(),
                    "window_balanced");
                if (ready(w)) return detail;
            }
            if (detail["status"] == "failed") {
                std::cerr << "window failure code=" << Text(detail, "error_code")
                          << " stage=" << Text(detail, "error_stage") << '\n';
                throw std::runtime_error("unexpected_window_failure");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        } while (Clock::now() < deadline);
        throw std::runtime_error("window_wait_" + state);
    };
    auto any = [](const auto&) { return true; };
    auto close = [&](const Json& task, bool cancel = false) {
        auto req = Parse("{}");
        if (cancel) {
            String(req, "task_id", Text(task, "task_id"), req.GetAllocator());
            runtime.Call("/tasks/cancel", req);
        } else {
            String(req, "runtime_task_id", Text(task, "runtime_task_id"), req.GetAllocator());
            String(req, "mode", "stop", req.GetAllocator());
            runtime.Call("/scheduler/batch/stop", req);
        }
        return wait(task, cancel ? "cancelled" : "stopped", any);
    };
    submit("requests", "results", true);
    if (!database) {
        auto loop = wait(submit("requests", "loop"), "failed", any);
        Check(loop["error_code"] == "WINDOW_SAME_TOPIC", "window_same_topic");
        const auto other = topic + "_other";
        broker.Topic(other, 1);
        broker.Produce(other, 0, R"({"v":1})");
        runtime.Add("peer", other, group + "occupied");
        {
            // This other member holds no partition of the input Topic. Assignment alone cannot detect it.
            Reader peer(runtime, "peer");
            auto event = peer.Next();
            Check(event.kind == BlockPollEvent::kData, "peer_join");
            peer.Ack(event);
            auto occupied = wait(submit("occupied", "results"), "failed", any, &peer);
            Check(occupied["error_code"] == "WINDOW_ASSIGNMENT_FAILED" && occupied["rows_affected"].GetInt() == 0,
                  "window_dedicated_group");
        }
        runtime.Add("entrant", other, group + "rebalance");
        {
            auto epoch = submit("rebalance", "results");
            wait(epoch, "running", any);
            Reader entrant(runtime, "entrant");
            auto lost = wait(epoch, "failed", any, &entrant);
            Check(lost["error_code"] == "WINDOW_ASSIGNMENT_LOST" && lost["rows_affected"].GetInt() == 0,
                  "window_rebalanced");
        }
        std::cout << "PASS: shared group rejected and live rebalance failed without publication\n" << std::flush;
    }
    auto task = submit("requests", "results");
    auto start = wait(task, "running", any);
    const auto& initial = start["result"]["window"];
    Check(initial["commit_policy"] == "after_success" && initial["partition_count"].GetInt() == 2 &&
              initial["partitions_without_progress"].GetInt() == 2 && initial["watermark_ms"].IsNull(),
          "window_empty_assignment");
    const std::vector<std::string> rows = {R"({"ts":0,"app":"a","ms":10})",      R"({"ts":1000,"app":"a","ms":20})",
                                           R"({"ts":2000,"app":"b","ms":null})", R"({"ts":299999,"app":"a","ms":null})",
                                           R"({"ts":300000,"app":"a","ms":7})",  R"({"ts":300000,"app":"a","ms":5})"};
    const int partitions[] = {0, 0, 1, 1, 0, 1};
    std::vector<KafkaMessage> sample;
    for (size_t i = 0; i < rows.size(); ++i) {
        KafkaMessage m;
        m.partition = partitions[i];
        m.value = rows[i];
        m.topic = topic;
        sample.push_back(m);
        broker.Produce(topic, partitions[i], rows[i]);
        if (i == 4) {
            auto idle = wait(task, "running", [](const auto& w) {
                return w["watermark_ms"].IsInt64() && w["watermark_ms"].GetInt64() == 299999 &&
                       w["active_groups"].GetInt() == 3;
            });
            Check(!idle["rows_affected"].GetInt64() && broker.Committed(topic, group + "requests", 0) == 3 &&
                      broker.Committed(topic, group + "requests", 1) == 2,
                  "window_no_output_commit");
        }
    }
    auto closed = [](const auto& w) { return w["closed_rows"].GetInt() == 2; };
    auto first = wait(task, "running", closed);
    Check(first["result"]["window"]["watermark_ms"].GetInt64() == 300000 &&
              first["result"]["window"]["active_groups"].GetInt() == 1,
          "window_sealed");
    const auto& progress = first["result"]["window"];
    Check(progress["source_batches"].GetUint64() == 6 && progress["acknowledged_batches"].GetUint64() == 6 &&
              progress["unacknowledged_rows"].GetUint64() == 0,
          "window_source_receipts");
    Check(ReadWindows(servers, output, group + "audit").size() == 2, "window_before_stop");
    auto stopped = close(task);
    Check(stopped["rows_affected"].GetInt64() == 3 && stopped["result"]["window"]["stopped_rows"].GetInt() == 1 &&
              stopped["result"]["publication"]["state"] == "finished",
          "window_drain");
    const auto messages = ReadWindows(servers, output, group + "audit");
    Check(messages.size() == 3, "window_results");
    auto query = SqlParser().Parse(projection + "dataframe.requests" + suffix);
    auto config = ParseStructuredConfig(source["payload_options"]["source"]);
    config.max_batch_rows = 6;
    auto batch = DecodeStructured(config, sample).ValueOrDie();
    AggregatePlan plan;
    std::string error;
    Check(query.aggregation && BindAggregation(query.aggregation, batch->schema(), &plan, &error),
          "window_finite_bind");
    auto reference =
        ComputeAggregation(
            plan, [&]() -> AggregateBatch { return std::exchange(batch, {}); }, 65536, [] { return false; })
            .ValueOrDie();
    Check(reference->num_rows() == 3, "window_finite_count");
    const char* types[] = {"utf8", "int64", "int64", "utf8", "int64", "int64", "int64", "float64"};
    for (int i = 0; i < 3; ++i) {
        const auto& message = messages[i];
        Check(message["publication_id"] == stopped["result"]["publication"]["publication_id"], "window_publication");
        const auto& data = message["data"];
        for (int c = 0; c < reference->num_columns(); ++c) {
            auto field = reference->schema()->field(c)->name();
            Check(message["schema"]["fields"][c]["type"] == types[c], "window_type");
            auto scalar = reference->column(c)->GetScalar(i).ValueOrDie();
            const auto& value = data[field.c_str()];
            if (c == 3)
                Check(value == (i < 2 ? "watermark" : "stopped"), "window_status");
            else if (!scalar->is_valid)
                Check(value.IsNull(), "window_null");
            else if (c == 7)
                Check(value.GetDouble() == std::static_pointer_cast<arrow::DoubleScalar>(scalar)->value, "window_avg");
            else
                Check(value == scalar->ToString().c_str(), "window_value");
        }
    }
    std::cout
        << "PASS: verified 2 watermark rows and 1 stopped row against finite SQL, including types, keys and receipts\n"
        << std::flush;
    for (int p : {0, 1}) Check(broker.Committed(topic, group + "requests", p) == 3, "window_offsets");
    if (database) {
        auto* leases =
            static_cast<IDatabaseChannelLeaseProvider*>(runtime.loader->First(IID_DATABASE_CHANNEL_LEASE_PROVIDER));
        Check(leases, "database_plugin");
        const auto table = "win_" + topic.substr(topic.size() - 12);
        for (const std::string type : {"sqlite", "mysql", "postgres"}) {
            auto db = leases->AcquireChannel(type.c_str(), "work");
            Check(bool(db), "database_lease");
            const auto name = type + "_input";
            const auto target = type + ".work." + table;
            auto exec = [&](const std::string& sql) { Check(db->ExecuteSql(sql.c_str()) >= 0, "fixture_table"); };
            const auto bad = wait(submit(name, target), "failed", any);
            Check(bad["error_stage"] == "sink_bind" && bad["result"]["window"]["source_batches"].GetInt() == 0,
                  "missing_table_before_input");
            const std::string columns =
                "(n BIGINT NOT NULL, app TEXT NOT NULL, window_start BIGINT NOT NULL, "
                "window_end BIGINT NOT NULL, window_status TEXT NOT NULL, valid_n BIGINT NOT NULL, "
                "total_ms BIGINT, avg_ms " +
                std::string(type == "sqlite"  ? "REAL"
                            : type == "mysql" ? "DOUBLE"
                                              : "DOUBLE PRECISION") +
                ")";
            if (type == "sqlite") {
                for (const std::string replacement : {"n SMALLINT", "other BIGINT"}) {
                    auto invalid = columns;
                    invalid.replace(1, 8, replacement);
                    exec("CREATE TABLE " + table + invalid);
                    auto rejected = wait(submit(name, target), "failed", any);
                    const auto& summary = rejected["result"];
                    Check(rejected["error_stage"] == "sink_bind" && !summary["window"]["source_batches"].GetInt() &&
                              Text(summary["publication"], "detail").find(": n") != std::string::npos,
                          "invalid_column_before_input");
                    exec("DROP TABLE " + table);
                }
            }
            if (type == "mysql") {
                exec("CREATE TABLE " + table + columns + " ENGINE=MyISAM");
                auto unsupported = wait(submit(name, target), "failed", any);
                Check(unsupported["error_stage"] == "sink_bind", "non_transactional_table");
                exec("DROP TABLE " + table);
            }
            for (int p : {0, 1})
                Check(broker.Committed(topic, group + name, p) == RD_KAFKA_OFFSET_INVALID, "zero_consumption");
            exec("CREATE TABLE " + table + columns + (type == "mysql" ? " ENGINE=InnoDB" : ""));
            auto verify = [&](size_t expected) {
                IBatchReader* raw = nullptr;
                auto sql = "SELECT app,window_start,window_end,window_status,n,valid_n,total_ms,avg_ms FROM " + table +
                           " ORDER BY window_start,app";
                Check(!db->CreateReader(sql.c_str(), &raw) && raw, "read_window_table");
                auto release = [](IBatchReader* r) {
                    r->Close();
                    r->Release();
                };
                std::unique_ptr<IBatchReader, decltype(release)> reader(raw, release);
                size_t index = 0;
                const uint8_t* bytes;
                size_t size;
                int rc;
                while ((rc = reader->Next(&bytes, &size)) == 0) {
                    auto buffer = std::make_shared<arrow::io::BufferReader>(arrow::Buffer::Wrap(bytes, size));
                    auto stream = arrow::ipc::RecordBatchStreamReader::Open(buffer).ValueOrDie();
                    std::shared_ptr<arrow::RecordBatch> batch;
                    Check(stream->ReadNext(&batch).ok() && batch, "read_window_batch");
                    for (int64_t r = 0; r < batch->num_rows(); ++r, ++index) {
                        Check(index < expected && batch->num_columns() == 8, "window_table_shape");
                        for (int c = 0; c < 8; ++c) {
                            auto actual = batch->column(c)->GetScalar(r).ValueOrDie();
                            const auto& value = messages[index]["data"][reference->schema()->field(c)->name().c_str()];
                            if (value.IsNull())
                                Check(!actual->is_valid, "window_table_null");
                            else if (c == 7)
                                Check(actual->is_valid && std::stod(actual->ToString()) == value.GetDouble(),
                                      "window_table_mean");
                            else
                                Check(actual->is_valid && value == actual->ToString().c_str(), "window_table_value");
                        }
                    }
                }
                Check(rc == 1 && index == expected, "window_table_count");
            };
            if (type == "sqlite") {
                exec("CREATE TRIGGER reject_group BEFORE INSERT ON " + table +
                     " WHEN NEW.app='b' BEGIN SELECT RAISE(ABORT,'group rejected'); END");
                auto failed = wait(submit("rollback_input", target), "failed", any);
                const auto& report = failed["result"]["publication"];
                Check(failed["error_stage"] == "sink_write" && !report["confirmed_rows"].GetInt() &&
                          report["rolled_back_rows"].GetInt() == 2 && report["input_rows"].GetInt() == 2,
                      "database_rollback");
                auto check_offsets = [&](const auto& detail, const std::string& channel) {
                    const auto& w = detail["result"]["window"];
                    const auto& pending = w["pending_offsets"];
                    Check(pending.Size() == 1 && pending[0]["next_offset"].GetInt64() == 3 &&
                              w["acknowledged_batches"].GetInt() == 5,
                          "database_pending_offset");
                    for (int p : {0, 1})
                        Check(broker.Committed(topic, group + channel, p) ==
                                  (p == pending[0]["partition"].GetInt() ? 2 : 3),
                              "database_blocked_offsets");
                };
                check_offsets(failed, "rollback_input");
                verify(0);
                exec("DROP TRIGGER reject_group");
                std::shared_ptr<IDatabaseAtomicSession> lock;
                Check(dynamic_cast<IDatabaseAtomicTarget&>(*db).AcquireAtomicSession({}, &lock).ok() &&
                          lock->Begin().ok(),
                      "lock_session");
                uint64_t affected = 0;
                Check(lock->ExecutePrepared(("DELETE FROM " + table + " WHERE 0").c_str(), nullptr, 0, &affected).ok(),
                      "lock_table");
                auto slow = submit("slow_input", target);
                auto held = wait(slow, "running", [](const auto& w) {
                    return w["watermark_ms"].IsInt64() && w["watermark_ms"].GetInt64() == 300000 &&
                           w["unacknowledged_rows"].GetInt() == 1;
                });
                Check(held["result"]["window"]["last_delivery"]["rows"].GetInt() == 2, "bounded_page");
                check_offsets(held, "slow_input");
                auto cancelled = close(slow, true);
                Check(!cancelled["result"]["window"]["stopped_rows"].GetInt() &&
                          !cancelled["result"]["publication"]["confirmed_rows"].GetInt(),
                      "cancel_without_drain");
                check_offsets(cancelled, "slow_input");
                Check(lock->Rollback().ok(), "unlock");
                lock->Close();
                verify(0);
            }
            auto job = submit(name, target);
            wait(job, "running", closed);
            verify(2);
            auto end = close(job);
            const auto& receipt = end["result"]["publication"];
            Check(receipt["confirmed_rows"].GetInt() == 3 && receipt["input_rows"].GetInt() == 3 &&
                      !receipt["rolled_back_rows"].GetInt() && !receipt["not_sent_rows"].GetInt() &&
                      !receipt["unknown_rows"].GetInt() && receipt["target"] == target.c_str(),
                  "database_receipt");
            const auto& window = end["result"]["window"];
            const auto& offsets = window["acknowledged_offsets"];
            Check(offsets.Size() == 2 && window["pending_offsets"].Empty(), "offset_summary");
            for (int p : {0, 1})
                Check(offsets[p]["partition"].GetInt() == p &&
                          offsets[p]["next_offset"].GetInt64() == broker.Committed(topic, group + name, p),
                      "observed_commit");
            const auto& last = window["last_delivery"];
            Check(last["window_start"].GetInt64() == 300000 && last["window_end"].GetInt64() == 600000 &&
                      last["window_status"] == "stopped" && last["first_row"].GetInt() == 3 &&
                      last["source_batch"].GetInt() == 6 && last["confirmed_rows"].GetInt() == 1 &&
                      receipt["binding"]["replay_may_duplicate"].GetBool(),
                  "tail_range");
            verify(3);
            for (int p : {0, 1}) Check(broker.Committed(topic, group + name, p) == 3, "database_offsets");
            exec("DROP TABLE " + table);
            std::cout << "PASS: " << type << " windows match Kafka before and after stop" << std::endl;
        }
        return;
    }
    auto resume = submit("requests", "results");
    wait(resume, "running", any);
    broker.Produce(topic, 0, R"({"ts":600000,"app":"ignored","ms":-1})");
    auto deadline = Clock::now() + std::chrono::seconds(10);
    while (broker.Committed(topic, group + "requests", 0) != 4 && Clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    Check(broker.Committed(topic, group + "requests", 0) == 4, "window_filtered_offset");
    auto resumed = close(resume);
    Check(resumed["result"]["window"]["watermark_ms"].IsNull() && !resumed["rows_affected"].GetInt64(),
          "window_resume_empty");
    for (bool cancel : {true, false}) {
        auto replay = submit("replay", "results");
        wait(replay, "running", closed);
        auto end = close(replay, cancel);
        Check(end["rows_affected"].GetInt() == (cancel ? 2 : 3) &&
                  end["result"]["window"]["active_groups"].GetInt() == int(cancel),
              "window_replay");
        for (int p : {0, 1})
            Check(broker.Committed(topic, group + "replay", p) == RD_KAFKA_OFFSET_INVALID, "window_none");
    }
    auto failed = wait(submit("failure", "small"), "failed", any);
    Check(failed["error_stage"] == "sink_encode" && failed["result"]["publication"]["not_sent_rows"].GetInt64() == 2 &&
              !failed["rows_affected"].GetInt64(),
          "window_write_failure");
    const auto& failure = failed["result"]["window"];
    Check(failure["source_batches"].GetUint64() == failure["acknowledged_batches"].GetUint64() + 1 &&
              failure["unacknowledged_rows"].GetUint64() == 1,
          "window_unconfirmed_block");
    Check(broker.Committed(topic, group + "failure", 0) < 3 || broker.Committed(topic, group + "failure", 1) < 3,
          "window_failed_offset");
    Check(ReadWindows(servers, output, group + "audit").size() == 8, "window_replay_visible");
    std::cout << "PASS: after_success resume, none replay, cancellation without tail, failed Write without source "
                 "acknowledgement\n";
}

void Recovery(const Json& plan, bool reopen) {
    auto profiles = ReadJson(Text(plan, "manifest"));
    const auto topic = Text(plan, "topic") + "_recovery", group = Text(plan, "group") + "_recovery";
    auto workspace = std::filesystem::path(Text(plan, "workspace")) / "recovery";
    std::filesystem::create_directories(workspace);
    Broker broker(profiles["PLAINTEXT"]);
    Runtime rt(profiles["PLAINTEXT"], workspace.string(), reopen);
    const std::string sql = "SELECT value, time_ms FROM kafka.samples INTO kafka.copies";
    if (!reopen) {
        rt.Add("samples", topic, group);
        rt.Add("uncommitted", topic, group + "_none", "none");
        auto sink = Parse(
            R"({"name":"copies","connection_name":"real","role":"sink","payload_kind":"structured","payload_options":{"sink":{"encoding":"json","entity":"metrics","schema_version":1,"record_kind":"event","key_fields":["value"]}}})");
        String(sink, "topic", topic + "_out", sink.GetAllocator());
        rt.Call("/channels/kafka/channels/add", sink);
        auto create = Parse(R"({"name":"copy","auto_start":true})");
        String(create, "sql_text", sql, create.GetAllocator());
        auto job = rt.Call("/tasks/jobs/create", create);
        auto start = Parse(R"({"revision":1})");
        String(start, "job_id", Text(job, "job_id"), start.GetAllocator());
        rt.Call("/tasks/jobs/start", start);
    } else {
        broker.Produce(topic, 0, R"({"v":3,"t":1700000000001})");
    }
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    while (Clock::now() < deadline) {
        auto jobs = rt.Call("/tasks/jobs/list", Parse("{}"));
        auto& job = jobs["items"][0];
        auto& decision = job["recovery"];
        auto& e = decision["evidence"];
        if (Text(job, "state") == "review_required") {
            std::cerr << "Kafka recovery decision: " << Text(decision, "reason")
                      << " code=" << Text(job["last_run"], "error_code") << "\n";
            Check(false, "unexpected_kafka_review");
        }
        if (Text(e, "output") == "confirmed" && e["positions"].Size() == 2 &&
            e["positions"][0]["next_offset"].GetInt64() == (reopen ? 2 : 1)) {
            Check(broker.Committed(topic, group, 0) == (reopen ? 2 : 1) && broker.Committed(topic, group, 1) == 1,
                  "recovery_offsets");
            if (reopen) {
                Check(Text(decision, "trigger") == "service_restart" && Text(e, "method") == "kafka_offsets" &&
                          e["actual_starts"].Size() == 2 && e["actual_starts"][0]["next_offset"] == 1 &&
                          e["actual_starts"][1]["next_offset"] == 1 && e["confirmed_rows"] == 1,
                      "actual_resume");
                auto stop = Parse("{}");
                String(stop, "job_id", Text(job, "job_id"), stop.GetAllocator());
                String(stop, "task_id", Text(job, "active_task_id"), stop.GetAllocator());
                rt.Call("/tasks/jobs/stop", stop);
            } else {
                auto request = Parse(R"({"require_continuous":true})");
                auto& a = request.GetAllocator();
                String(request, "sql", sql, a);
                auto classification = rt.Call("/scheduler/sql/classify", request);
                rapidjson::Value previous(rapidjson::kObjectType);
                previous.AddMember("bindings", classification["bindings"], a).AddMember("evidence", e, a);
                request.AddMember("previous_run", previous, a);
                auto& evidence = request["previous_run"]["evidence"];
                evidence["positions"][0]["next_offset"].SetInt64(0);
                Check(rt.Call("/scheduler/sql/classify", request).HasMember("recovery_reason"), "mismatched_commit");
                evidence["positions"][0]["next_offset"].SetInt64(1);
                String(evidence, "output", "unknown", a);
                Check(rt.Call("/scheduler/sql/classify", request).HasMember("recovery_reason"), "unknown_delivery");
                String(evidence, "output", "confirmed", a);
                auto cold = Parse(
                    R"({"require_continuous":true,"sql":"SELECT value, time_ms FROM kafka.uncommitted INTO kafka.copies"})");
                auto uncommitted = rt.Call("/scheduler/sql/classify", cold);
                request["sql"] = cold["sql"];
                request["previous_run"]["bindings"] = uncommitted["bindings"];
                Check(rt.Call("/scheduler/sql/classify", request).HasMember("recovery_reason"), "none_no_restart");
            }
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Check(false, "recovery_timeout");
}
void WindowRestart(const Json& plan, const std::string& phase) {
    auto profiles = ReadJson(Text(plan, "manifest"));
    auto& profile = profiles["PLAINTEXT"];
    const std::string servers = profile["connection"]["bootstrap_servers"][0].GetString();
    const bool first = phase == "window_open", reference = phase == "window_reference";
    const auto topic = Text(plan, "topic") + "_checkpoint",
               group = Text(plan, "group") + (reference ? "_continuous" : "_checkpoint");
    const auto output = topic + (reference ? "_continuous" : "_out");
    const bool missing = phase == "window_missing";
    const auto root = std::filesystem::path(Text(plan, "workspace"));
    const auto workspace = root / (missing ? "missing" : reference ? "continuous" : "checkpoint");
    std::filesystem::create_directories(workspace);
    if (missing) {
        // The original process is gone. Reopen its frozen task and channel metadata
        // in isolation without the execution store. The original remains intact.
        for (const auto& file : std::filesystem::directory_iterator(root / "checkpoint")) {
            const auto name = file.path().filename().string();
            if (name == "tasks.db" || name == "tasks.db-wal" || name == "kafka.db" || name == "kafka.db-wal")
                std::filesystem::copy_file(file.path(), workspace / name);
        }
    }
    Broker broker(profile);
    Runtime rt(profile, workspace.string(), !first && !reference);
    const std::string sql =
        "SELECT app, window_start, window_end, window_status, COUNT(*) AS n, COUNT(ms) AS valid_n, "
        "SUM(ms) AS total_ms, AVG(ms) AS avg_ms, MIN(ms) AS min_ms, MAX(ms) AS max_ms FROM kafka.requests "
        "WHERE ms IS NULL OR ms>=0 GROUP BY app WINDOW TUMBLING(ts UNIT unix_ms, INTERVAL 5 MINUTE) "
        "WATERMARK DELAY INTERVAL 0 SECOND INTO kafka.results";
    if (first || reference) {
        auto source = WindowSource();
        String(source, "topic", topic, source.GetAllocator());
        String(source, "consumer_group", group, source.GetAllocator());
        String(source["payload_options"]["source"], "commit_policy", "after_success", source.GetAllocator());
        rt.Call("/channels/kafka/channels/add", source);
        auto sink = WindowSink();
        String(sink, "name", "results", sink.GetAllocator());
        String(sink, "topic", output, sink.GetAllocator());
        rt.Call("/channels/kafka/channels/add", sink);
        auto create = Parse(R"({"name":"window","auto_start":true})");
        String(create, "sql_text", sql, create.GetAllocator());
        auto job = rt.Call("/tasks/jobs/create", create);
        auto start = Parse(R"({"revision":1})");
        String(start, "job_id", Text(job, "job_id"), start.GetAllocator());
        rt.Call("/tasks/jobs/start", start);
    }
    const auto until = Clock::now() + std::chrono::seconds(30);
    bool stopping = false;
    while (Clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        auto jobs = rt.Call("/tasks/jobs/list", Parse("{}"));
        auto& job = jobs["items"][0];
        auto& decision = job["recovery"];
        auto& e = decision["evidence"];
        if (missing || phase == "window_stopped") {
            if (missing && Text(job, "state") != "review_required") continue;
            Check(job["active_task_id"].IsNull() && job["last_task_id"] == e["manifest"]["run_id"],
                  "window_no_dispatch");
            if (missing) {
                Check(decision["needs_ack"].GetBool() && Text(decision, "reason").find("检查点") != std::string::npos,
                      "window_review_reason");
            } else {
                Check(job["desired_state"] == "stopped" && decision["state"] == "stopped" &&
                          e["checkpoint_state"] == "stopped",
                      "window_stopped_after_restart");
            }
            Check(broker.Committed(topic, group, 0) == (missing ? 2 : 5) &&
                      broker.Committed(topic, group, 1) == (missing ? 1 : 4),
                  "window_no_new_commit");
            Check(ReadWindows(servers, output, group + "_unchanged").size() == (missing ? 0u : 3u),
                  "window_no_new_output");
            std::cout << "PASS: " << phase << " no new execution, delivery or commit" << std::endl;
            return;
        }
        if (Text(job, "state") == "review_required" || Text(job, "state") == "failed") {
            std::cerr << "Window recovery decision " << Text(decision, "reason") << " " << Text(decision, "last_error")
                      << std::endl;
            Check(false, "unexpected_window_review");
        }
        if (stopping) {
            if (Text(e, "checkpoint_state") != "stopped" || !job["active_task_id"].IsNull()) continue;
            auto rows = ReadWindows(servers, output, group + "_audit");
            Check(rows.size() == 3 && rows[2]["data"]["window_status"] == "stopped", "window_stop_once");
            const auto& data = rows[0]["data"];
            Check(data["app"] == "a" && data["window_start"] == "0" && data["window_status"] == "watermark" &&
                      data["n"] == "5" && data["valid_n"] == "4" && data["total_ms"] == "100" &&
                      data["avg_ms"].GetDouble() == 25 && data["min_ms"] == "10" && data["max_ms"] == "40",
                  "window_merged_values");
            Check(rows[1]["data"]["window_start"] == "300000" && rows[1]["data"]["total_ms"] == "16", "window_next");
            if (!reference) {
                auto continuous = ReadWindows(servers, topic + "_continuous", group + "_compare");
                Check(continuous.size() == rows.size(), "window_compare_count");
                for (size_t i = 0; i < rows.size(); ++i)
                    Check(
                        continuous[i]["data"] == rows[i]["data"] && continuous[i]["result_id"] == rows[i]["result_id"],
                        "window_compare");
                std::cout << "PASS: window restart generation 3 from [2,1] to [5,4], COUNT 5/4 SUM 100 AVG 25 MIN 10 "
                             "MAX 40, continuous match"
                          << std::endl;
            }
            return;
        }
        if (Text(e, "checkpoint_state") != "published") continue;
        auto& m = e["manifest"];
        if (m["generation"] != (first ? 3 : 9)) continue;
        Check(Text(e, "checkpoint_ref").size() == 64 && !e.HasMember("checkpoint") && !m.HasMember("groups") &&
                  m["state_bytes"].GetUint64() > 0 && m["active_groups"] == 1 && m["positions"].Size() == 2,
              "window_reference_only");
        for (int p : {0, 1}) {
            const int64_t expected = (first ? 2 : 5) - p;
            Check(m["positions"][p]["partition"] == p && m["positions"][p]["next_offset"] == expected &&
                      broker.Committed(topic, group, p) == expected,
                  "window_committed");
        }
        if (first) {
            Check(m["output"] == "none" && m["watermark_ms"] == 120000 &&
                      ReadWindows(servers, output, group + "_audit").empty(),
                  "window_unclosed");
            auto req = Parse(R"({"require_continuous":true})");
            auto& a = req.GetAllocator();
            String(req, "sql", sql, a);
            auto current = rt.Call("/scheduler/sql/classify", req);
            auto previous = Parse(R"({"revision":1})");
            String(previous, "job_id", Text(job, "job_id"), previous.GetAllocator());
            previous.AddMember("bindings", current["bindings"], a).AddMember("evidence", e, a);
            req.AddMember("previous_run", previous.Move(), a);
            auto& prior = req["previous_run"]["evidence"];
            String(prior, "checkpoint_state", "candidate", a);
            Check(rt.Call("/scheduler/sql/classify", req).HasMember("recovery"), "window_candidate_confirmed");
            String(prior, "checkpoint_state", "intent", a);
            Check(rt.Call("/scheduler/sql/classify", req).HasMember("recovery_reason"), "window_inflight");
            String(prior, "checkpoint_state", "candidate", a);
            req["previous_run"]["revision"].SetInt(2);
            Check(rt.Call("/scheduler/sql/classify", req).HasMember("recovery_reason"), "window_changed_revision");
            req["previous_run"]["revision"].SetInt(1);
            auto saved = Text(prior, "checkpoint_ref");
            String(prior, "checkpoint_ref", std::string(64, '0'), a);
            Check(rt.Call("/scheduler/sql/classify", req).HasMember("recovery_reason"), "window_corrupt");
            String(prior, "checkpoint_ref", saved, a);
            String(req["previous_run"]["bindings"], "window_plan_hash", "changed", a);
            Check(rt.Call("/scheduler/sql/classify", req).HasMember("recovery_reason"), "window_changed_plan");
            std::cout << "PASS: window checkpoint persisted before abrupt exit" << std::endl;
            std::_Exit(0);
        }
        Check(m["watermark_ms"] == 600000 && m["closed_rows"] == 2 && m["output"] == "confirmed" &&
                  m["confirmed_rows"] == 1 && !Text(m, "publication_id").empty(),
              "window_watermark");
        if (!reference)
            Check(Text(decision, "trigger") == "service_restart" && e["restored_generation"] == 3 &&
                      e["actual_starts"][0]["next_offset"] == 2 && e["actual_starts"][1]["next_offset"] == 1,
                  "window_resume_binding");
        auto stop = Parse("{}");
        String(stop, "job_id", Text(job, "job_id"), stop.GetAllocator());
        String(stop, "task_id", Text(job, "active_task_id"), stop.GetAllocator());
        rt.Call("/tasks/jobs/stop", stop);
        stopping = true;
    }
    std::cerr << "window phase " << phase << std::endl;
    Check(false, "window_restart_timeout");
}
void Run(const Json& plan, char* path) {
    auto profiles = ReadJson(Text(plan, "manifest"));
    const auto label = Text(plan, "profile"), topic = Text(plan, "topic"), group = Text(plan, "group"),
               workspace = Text(plan, "workspace");
    Broker broker(profiles["PLAINTEXT"]);
    if (plan["database"].GetBool()) {
        Runtime runtime(profiles[label.c_str()], workspace, false, true);
        Windows(runtime, broker, topic, group, profiles["PLAINTEXT"]["connection"]["bootstrap_servers"][0].GetString(),
                true);
        return;
    }
    if (plan["windows"].GetBool()) {
        auto source = topic + "_recovery";
        broker.Topic(source, 2);
        broker.Topic(source + "_out", 1);
        for (int p : {0, 1}) broker.Produce(source, p, R"({"v":1,"t":1700000000000})");
        auto child = [&](std::string phase) {
            pid_t pid;
            char binary[] = "/proc/self/exe";
            char* args[] = {binary, path, phase.data(), nullptr};
            Check(!posix_spawn(&pid, binary, nullptr, nullptr, args, environ), "recovery_spawn");
            int status = 0;
            Check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status), "recovery_process");
        };
        const auto checkpoint = topic + "_checkpoint";
        broker.Topic(checkpoint, 2);
        broker.Topic(checkpoint + "_out", 1);
        broker.Topic(checkpoint + "_continuous", 1);
        broker.Produce(checkpoint, 0, R"({"app":"a","ts":1000,"ms":10})");
        broker.Produce(checkpoint, 0, R"({"app":"a","ts":120000,"ms":null})");
        broker.Produce(checkpoint, 1, R"({"app":"a","ts":175000,"ms":20})");
        child("window_open");
        broker.Produce(checkpoint, 0, R"({"app":"a","ts":200000,"ms":30})");
        broker.Produce(checkpoint, 1, R"({"app":"a","ts":240000,"ms":40})");
        broker.Produce(checkpoint, 0, R"({"app":"a","ts":300000,"ms":7})");
        broker.Produce(checkpoint, 1, R"({"app":"a","ts":300000,"ms":9})");
        broker.Produce(checkpoint, 0, R"({"app":"a","ts":600000,"ms":11})");
        broker.Produce(checkpoint, 1, R"({"app":"a","ts":600000,"ms":13})");
        child("window_missing");
        child("window_reference");
        child("open");
        child("resume");
        {
            Runtime runtime(profiles[label.c_str()], workspace);
            Windows(runtime, broker, topic, group,
                    profiles["PLAINTEXT"]["connection"]["bootstrap_servers"][0].GetString(), false);
        }
        broker.WaitForDeparture(group + "_checkpoint");
        child("window_resume");
        broker.Produce(checkpoint, 0, R"({"app":"a","ts":900000,"ms":15})");
        child("window_stopped");
        return;
    }
    broker.Topic(topic);
    broker.Produce(topic, 0, R"({"v":1,"t":1700000000000})");
    broker.Produce(topic, 1, R"({"v":2,"t":1700000000000})");
    {
        Runtime runtime(profiles[label.c_str()], workspace);
        runtime.Add("events", topic, group);
        std::set<std::pair<int32_t, int64_t>> original;
        std::cout << "CHECK: initial read " << label << std::endl;
        {
            Reader reader(runtime, "events");
            auto event = reader.Next();
            original.insert(Identity(event));
            Check(reader->ReleaseBlock(event.batch) == 0, "unconfirmed_release");
        }
        for (int p = 0; p < 2; ++p)
            Check(broker.Committed(topic, group, p) == RD_KAFKA_OFFSET_INVALID, "no_implicit_commit");
        {
            Reader reader(runtime, "events");
            std::cout << "CHECK: same-group replay " << label << std::endl;
            std::set<std::pair<int32_t, int64_t>> replay;
            for (int i = 0; i < 2; ++i) {
                auto event = reader.Next();
                replay.insert(Identity(event));
                reader.Ack(event);
            }
            Check(replay.count(*original.begin()) && replay.size() == 2, "same_group_replay");
        }
        for (int p = 0; p < 2; ++p) Check(broker.Committed(topic, group, p) == 1, "partition_commit");
        {
            Reader reader(runtime, "events");
            std::cout << "CHECK: resume " << label << std::endl;
            // Resume is proven by a new offset, not by an unassigned consumer timing out.
            broker.Produce(topic, 0, R"({"v":3,"t":1700000000000})");
            auto event = reader.Next();
            Check(Identity(event) == std::make_pair(int32_t(0), int64_t(1)), "resume_committed");
            reader.Ack(event);
            if (label == "GSSAPI" || label == "OAUTHBEARER") {
                const auto until = Clock::now() + std::chrono::seconds(label == "GSSAPI" ? 70 : 35);
                while (Clock::now() < until)
                    Check(reader->PollBlock(100).kind == BlockPollEvent::kTimeout, "refresh_idle");
                broker.Produce(topic, 0, R"({"v":4,"t":1700000000000})");
                auto refreshed = reader.Next();
                Check(Identity(refreshed).second == 2, "refreshed_consumer");
                reader.Ack(refreshed);
            }
            const auto before = Clock::now();
            reader->Cancel();
            Check(reader->PollBlock(30000).kind == BlockPollEvent::kCancelled, "cancel_poll");
            Check(Clock::now() - before < std::chrono::seconds(1), "bounded_cancel");
        }
        if (label == "PLAIN") {
            auto connection = Parse(Encode(profiles[label.c_str()]["connection"]));
            String(connection, "name", "invalid", connection.GetAllocator());
            String(connection["credential_bindings"]["password"], "value", "intentional-invalid-source-password",
                   connection.GetAllocator());
            runtime.Call("/channels/kafka/connections/add", connection);
            runtime.Add("wrong", topic, group + "_wrong", "after_success", 1048576, "invalid");
            Reader reader(runtime, "wrong");
            Check(reader.Next().kind == BlockPollEvent::kError, "wrong_auth_fails");
            Check(broker.Committed(topic, group + "_wrong", 0) == RD_KAFKA_OFFSET_INVALID, "wrong_auth_no_commit");
        }
        if (label == "PLAINTEXT") {
            runtime.Add("none", topic, group + "_none", "none");
            for (int i = 0; i < 2; ++i) {
                Reader reader(runtime, "none");
                auto event = reader.Next();
                Check(Identity(event).second == 0, "none_replay");
                reader.Ack(event);
            }
            for (int p = 0; p < 2; ++p)
                Check(broker.Committed(topic, group + "_none", p) == RD_KAFKA_OFFSET_INVALID, "none_no_commit");
            for (int i = 0; i < 3; ++i) {
                auto bad = topic + "_bad" + std::to_string(i);
                broker.Topic(bad, 1);
                broker.Produce(bad, 0, i == 0 ? "{broken" : i == 1 ? "" : std::string(256, 'x'), i == 1);
                auto name = "bad" + std::to_string(i);
                runtime.Add(name, bad, group + name, "after_success", 128);
                {
                    Reader reader(runtime, name.c_str());
                    auto error = reader.Next();
                    Check(error.kind == BlockPollEvent::kError, "bad_message_fails");
                }
                Check(broker.Committed(bad, group + name, 0) == RD_KAFKA_OFFSET_INVALID, "bad_message_no_commit");
            }
            auto missing = topic + "_missing";
            runtime.Add("missing", missing, group + "_missing");
            {
                Reader reader(runtime, "missing");
                Check(reader.Next().kind == BlockPollEvent::kError, "missing_topic_fails");
            }
            Check(!broker.Exists(missing), "no_auto_create");
            Sql(runtime, broker, topic + "_sql", group + "_sql");
            ContinuousTransfer(runtime, broker, topic + "_raw", group + "_raw");
        }
    }
    std::cout << "PASS: " << label
              << " structured source, same-group replay, partition offsets, resume and cancellation\n";
}
}  // namespace
int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) return 2;
    try {
        if (argc == 3 && std::string(argv[2]).find("window_") == 0)
            WindowRestart(ReadJson(argv[1]), argv[2]);
        else if (argc == 3)
            Recovery(ReadJson(argv[1]), std::string(argv[2]) == "resume");
        else
            Run(ReadJson(argv[1]), argv[1]);
        return 0;
    } catch (const Failure& error) {
        std::cerr << "FAIL: " << error.code << " stage=" << error.stage << '\n';
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
    }
    return 1;
}
