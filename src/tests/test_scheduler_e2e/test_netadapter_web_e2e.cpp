// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <common/error_code.h>
#include <framework/interfaces/iblock_stream_channel_descriptor.h>
#include <framework/interfaces/iblock_stream_factory.h>
#include <framework/interfaces/iblock_stream_reader.h>
#include <framework/interfaces/icapture_backend.h>
#include <framework/interfaces/irouter_handle.h>
#include <httplib.h>
#include <plugins/npi/iprotocol.h>
#include <rapidjson/document.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>
#include <common/loader.hpp>

#include <cassert>
#include <filesystem>
#include <thread>
#include <vector>

using namespace flowsql;

namespace {
class TestBlockSource final : public IBlockStreamChannel {
 public:
    explicit TestBlockSource(const char* category) : category_(category) {}
    const char* Category() override { return category_; }
    const char* Name() override { return "input"; }
    const char* Type() override { return ChannelType::kBlockStream; }
    const char* Schema() override { return ""; }
    int Open() override { return 0; }
    int Close() override { return 0; }
    bool IsOpened() const override { return false; }
    int Flush() override { return 0; }
    BlockPollEvent PollBlock(int) override {
        assert(false);
        return {};
    }
    int ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>&) override {
        assert(false);
        return 0;
    }
    void Cancel() override {}
    bool IsFinished() const override { return false; }

 private:
    const char* category_;
};

class TestBlockSources final : public IBlockStreamFactory, public IBlockStreamChannelDescriptor {
 public:
    IBlockStreamChannel* Get(const char* type, const char* name) override {
        if (std::string(name) != "input") return nullptr;
        for (auto* source : {&finite_, &live_, &legacy_})
            if (std::string(type) == source->Category()) return source;
        return nullptr;
    }
    void List(std::function<void(const char*, const char*, IBlockStreamChannel*)> callback) override {
        for (auto* source : {&finite_, &live_, &legacy_}) callback(source->Category(), source->Name(), source);
    }
    void DescribeChannelTypes(std::function<void(const BlockStreamChannelTypeDescriptor&)> callback) const override {
        for (const auto* category : {"finite_capture", "custom_live"}) {
            BlockStreamChannelTypeDescriptor descriptor;
            descriptor.channel_type = category;
            descriptor.is_finite = std::string(category) == "finite_capture";
            callback(descriptor);
        }
    }

 private:
    TestBlockSource finite_{"finite_capture"}, live_{"custom_live"}, legacy_{"legacy_capture"};
};

class Protocol final : public IProtocol {
 public:
    void Concurrency(int32_t) override {}
    protocol::Protocol Identify(int32_t, const uint8_t*, int32_t, const protocol::Layers*) override { return {}; }
    int32_t Layer(int32_t, const uint8_t*, int32_t, protocol::Layers* out) override {
        *out = {};
        return 0;
    }
    protocol::IDictionary* Dictionary() override { return nullptr; }
};

class Session final : public ICaptureBackendSession {
 public:
    explicit Session(const CaptureBackendConfig& config) {
        for (const auto& name : config.interfaces) {
            CaptureBackendInput input;
            input.interface_name = name;
            input.buffer_bytes = 1024 * 1024;
            inputs_.push_back(input);
        }
    }
    const std::vector<CaptureBackendInput>& Inputs() const override { return inputs_; }
    int TryRead(uint32_t, CapturePacketView*) override { return EAGAIN; }
    void ReleasePacket(uint32_t) override { assert(false); }
    CaptureBacklog Backlog(uint32_t) const override { return CaptureBacklog::kEmpty; }
    int64_t IdleTimeNs(uint32_t) const override { return 0; }
    int ReadCounters(uint32_t, CaptureCounters* out) override {
        *out = {};
        return 0;
    }
    void Cancel() override {}

 private:
    std::vector<CaptureBackendInput> inputs_;
};

std::atomic<int> open_failure{0};
class Provider final : public ICaptureBackendProvider {
 public:
    explicit Provider(const char* name) : name_(name) {}
    const char* Backend() const override { return name_; }
    int Open(const CaptureBackendConfig& config, std::shared_ptr<ICaptureBackendSession>* out, std::string*) override {
        if (int rc = open_failure.exchange(0)) return rc;
        *out = std::make_shared<Session>(config);
        return 0;
    }

 private:
    const char* name_;
};

fnRouterHandler Route(PluginLoader* loader, const std::string& uri) {
    fnRouterHandler result;
    loader->Traverse(IID_ROUTER_HANDLE, [&](void* value) {
        static_cast<IRouterHandle*>(value)->EnumRoutes([&](const RouteItem& item) {
            if (item.method == "POST" && item.uri == uri) result = item.handler;
        });
        return result ? -1 : 0;
    });
    assert(result);
    return result;
}

// All plugin callbacks and products are destroyed before the loader unloads its libraries.
class Runtime {
 public:
    enum class Mode { kCapture, kManaged, kMissingPlugin };
    explicit Runtime(const std::string& db, Mode mode = Mode::kCapture, const std::string& task_suffix = "")
        : loader_(PluginLoader::Single()) {
        if (mode == Mode::kCapture) loader_->Regist(IID_PROTOCOL, &protocol_);
        loader_->Regist(IID_CAPTURE_BACKEND_PROVIDER, &af_packet_);
        loader_->Regist(IID_CAPTURE_BACKEND_PROVIDER, &pfring_);
        loader_->Regist(IID_BLOCK_STREAM_FACTORY, static_cast<IBlockStreamFactory*>(&block_sources_));
        loader_->Regist(IID_BLOCK_STREAM_CHANNEL_DESCRIPTOR,
                        static_cast<IBlockStreamChannelDescriptor*>(&block_sources_));
        const int port = server_->bind_to_any_port("127.0.0.1");
        assert(port > 0);
        const std::string netadapter = "{\"db_path\":\"" + db + "\"}";
        const std::string web = "db_path=:memory:;gateway=127.0.0.1:" + std::to_string(port);
        const std::string semantics_option = "db_path=" + db + ".semantics";
        const std::string catalog_option = "data_dir=" + db + ".frames;operator_db_path=" + db + ".catalog";
        const auto task = "db_path=" + db + ".tasks" + task_suffix;
        const auto database =
            "type=sqlite;name=metrics;dataset_instance_id=interrupted_analysis;path=" + db + ".metrics";
        const auto npi = std::string("{\"ldfile\":\"") + FLOWSQL_NPI_PROTOCOLS_PATH + "\",\"concurrency\":2}";
        const auto addon = "operator_db_path=" + db + ".catalog;upload_dir=" + db + ".plugins";
        std::vector<const char*> libraries, options;
        auto add = [&](const char* library, const char* option = nullptr) {
            libraries.push_back(library);
            options.push_back(option);
        };
        add("libflowsql_config_channel.so", semantics_option.c_str());
        if (mode != Mode::kCapture) {
            add("libflowsql_database.so", database.c_str());
            add("libflowsql_npm_metadata.so");
            add("libflowsql_npi.so", npi.c_str());
        }
        add("libflowsql_netadapter.so", netadapter.c_str());
        add("libflowsql_builtin.so");
        add("libflowsql_catalog.so", catalog_option.c_str());
        if (mode == Mode::kManaged) add("libflowsql_binaddon.so", addon.c_str());
        add("libflowsql_scheduler.so");
        add("libflowsql_web.so", web.c_str());
        add("libflowsql_task.so", task.c_str());
        assert(loader_->Load(get_absolute_process_path(), libraries.data(), options.data(), libraries.size()) == 0);
        for (const auto* operation : {"definitions/query", "query", "add", "modify", "remove"}) {
            const std::string uri = std::string("/channels/stream/") + operation;
            const auto handler = Route(loader_, uri);
            server_->Post(uri, [uri, handler](const httplib::Request& req, httplib::Response& rsp) {
                std::string body;
                const auto rc = handler(uri, req.body, body);
                rsp.status = rc == error::OK ? 200 : rc == error::CONFLICT ? 409 : rc == error::UNAVAILABLE ? 503 : 400;
                rsp.set_content(body, "application/json");
            });
        }
        thread_ = std::thread([this] { assert(server_->listen_after_bind()); });
        server_->wait_until_ready();
        assert(loader_->StartAll() == 0);
    }
    ~Runtime() {
        assert(reader_ == nullptr);
        loader_->StopAll();
        server_->stop();
        thread_.join();
        server_.reset();
        assert(loader_->Unload() == 0);
    }
    rapidjson::Document Request(const std::string& operation, const std::string& body, int32_t expected = error::OK) {
        std::string response;
        const std::string uri = "/api/channels/stream/" + operation;
        const auto handler = Route(loader_, uri);
        assert(handler(uri, body, response) == expected);
        rapidjson::Document doc;
        doc.Parse(response.c_str());
        assert(!doc.HasParseError());
        return doc;
    }
    rapidjson::Document Job(const std::string& operation, const std::string& body) {
        std::string reply;
        auto uri = "/tasks/jobs/" + operation;
        assert(Route(loader_, uri)(uri, body, reply) == 0);
        rapidjson::Document result;
        result.Parse(reply.c_str());
        return result;
    }
    std::string AwaitCapture(const std::string& key, const std::string& trigger) {
        for (int i = 0; i < 250; ++i) {
            auto runs = Job("runs", "{" + key + "}");
            if (!runs["items"].Empty()) {
                const auto& run = runs["items"][0];
                const auto& data = run["evidence"];
                if (run["trigger"] == trigger.c_str() && data.HasMember("capture_start_ms")) {
                    assert(data["capture_start_ms"].GetInt64() > 0);
                    if (trigger == "service_restart") {
                        assert(data["gap"].GetBool() && data["gap_from_ms"].IsNull());
                        assert(data["gap_to_ms"] == data["capture_start_ms"]);
                        assert(runs["total"].GetInt() == 2);
                    }
                    return run["task_id"].GetString();
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        assert(false);
        return {};
    }
    void ActivateNpm(const std::string& db) {
        const auto file = db + ".so";
        std::filesystem::copy_file(FLOWSQL_NPM_BASIC_PLUGIN_PATH, file);
        const auto upload = R"({"type":"cpp","filename":"libflowsql_npm_basic.so","tmp_path":")" + file + "\"}";
        std::string reply;
        assert(Route(loader_, "/operators/upload")("/operators/upload", upload, reply) == error::OK);
        rapidjson::Document result;
        result.Parse(reply.c_str());
        const auto activate = std::string(R"({"type":"cpp","plugin_id":")") + result["plugin_id"].GetString() + "\"}";
        assert(Route(loader_, "/operators/activate")("/operators/activate", activate, reply) == error::OK);
    }
    void AwaitWriting(const std::string& key, const char* trigger) {
        for (int i = 0; i < 250; ++i) {
            auto runs = Job("runs", "{" + key + "}");
            const auto& run = runs["items"][0];
            const auto& data = run["evidence"];
            if (run["trigger"] == trigger && data.HasMember("run_status") && data["run_status"] == "writing") {
                assert(data["metadata_status"] == "known" && data["output"] == "isolated_run");
                assert(data["operator_task_id"].GetStringLength() && data["run_id"].GetStringLength());
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        assert(false);
    }
    void Acquire() {
        auto* factory = static_cast<IBlockStreamReaderFactory*>(loader_->First(IID_BLOCK_STREAM_READER_FACTORY));
        assert(factory);
        BlockStreamReaderConfig config;
        config.task_id = "web-test";
        config.source_category = "netadapter";
        config.source_name = "edge";
        config.pushed_filter_plan_json = R"({"version":1,"root":null})";
        assert(factory->CreateReader(config, &reader_) == 0 && reader_);
    }
    void CheckExecutionPolicy(const char* source, bool requires_async) {
        const auto handler = Route(loader_, "/scheduler/sql/classify");
        std::string response;
        const std::string request = std::string("{\"sql\":\"SELECT * FROM ") + source + "\"}";
        assert(handler("/scheduler/sql/classify", request, response) == error::OK);
        rapidjson::Document doc;
        doc.Parse(response.c_str());
        assert(std::string(doc["task_kind"].GetString()) == "batch");
        assert(doc.HasMember("requires_async") && doc["requires_async"].IsBool());
        assert(doc["requires_async"].GetBool() == requires_async);
    }
    void Release() {
        auto* factory = static_cast<IBlockStreamReaderFactory*>(loader_->First(IID_BLOCK_STREAM_READER_FACTORY));
        factory->ReleaseReader(reader_);
        reader_ = nullptr;
    }

 private:
    Protocol protocol_;
    TestBlockSources block_sources_;
    Provider af_packet_{"af_packet"}, pfring_{"pfring_classic"};
    PluginLoader* loader_;
    std::unique_ptr<httplib::Server> server_ = std::make_unique<httplib::Server>();
    std::thread thread_;
    IBlockStreamChannel* reader_ = nullptr;
};

void FixtureSql(const std::string& path, const std::string& sql) {
    sqlite3* db = nullptr;
    assert(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    assert(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
    if (sql.find("UPDATE") == 0) assert(sqlite3_changes(db) == 1);
    assert(sqlite3_close(db) == SQLITE_OK);
}

void TestInterruptedAnalysis(const std::string& db, const std::string& add) {
    using Mode = Runtime::Mode;
    const auto child = fork();
    assert(child >= 0);
    if (child == 0) {
        Runtime runtime(db, Mode::kManaged);
        runtime.ActivateNpm(db);
        runtime.Request("add", add);
        auto job = runtime.Job(
            "create",
            R"({"name":"采集分析","sql_text":"SELECT * FROM netadapter.edge USING npm.basic WITH features='basic,session' INTO sqlite.metrics","auto_start":true})");
        auto key = std::string("\"job_id\":\"") + job["job_id"].GetString() + "\"";
        runtime.Job("start", "{" + key + ",\"revision\":1}");
        runtime.AwaitWriting(key, "manual");
        _exit(0);  // Interrupt a live writer without running plugin shutdown or finalizing metadata.
    }
    int status = 0;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    const auto tasks = db + ".tasks";
    for (auto suffix : {".unknown", ".changed", ".missing", ".terminal"})
        FixtureSql(tasks, "VACUUM INTO '" + tasks + suffix + "'");
    FixtureSql(tasks + ".unknown", "UPDATE durable_job_runs SET evidence=json_set(evidence,'$.output','unknown')");
    FixtureSql(tasks + ".changed",
               "UPDATE durable_job_runs SET bindings_json=json_set(bindings_json,'$.capture_config','changed')");
    auto job_key = [](Runtime& runtime) {
        auto jobs = runtime.Job("list", "{}");
        assert(jobs["total"] == 1);
        return std::string("\"job_id\":\"") + jobs["items"][0]["job_id"].GetString() + "\"";
    };
    auto check_review = [&](const std::string& suffix, const char* reason, Mode mode = Mode::kManaged) {
        Runtime runtime(db, mode, suffix);
        const auto request = "{" + job_key(runtime) + "}";
        for (int i = 0; i < 250; ++i) {
            auto job = runtime.Job("detail", request);
            if (job["recovery"]["state"] == "review_required") {
                assert(job["recovery"]["needs_ack"].GetBool());
                assert(std::string(job["recovery"]["reason"].GetString()).find(reason) != std::string::npos);
                assert(runtime.Job("runs", request)["total"] == 1);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        assert(false);
    };
    check_review(".unknown", "交付状态无法确认");
    check_review(".changed", "绑定已变化");
    check_review(".missing", "算子不存在或不可用", Mode::kMissingPlugin);
    {
        Runtime runtime(db, Mode::kManaged);
        const auto key = job_key(runtime);
        const auto id = runtime.AwaitCapture(key, "service_restart");
        runtime.AwaitWriting(key, "service_restart");
        auto runs = runtime.Job("runs", "{" + key + "}");
        const auto& now = runs["items"][0]["evidence"];
        const auto& prior = runs["items"][1]["evidence"];
        assert(now["previous_run_id"] == prior["run_id"] && now["run_id"] != prior["run_id"]);
        assert(runs["items"][0]["task_id"] != runs["items"][1]["task_id"]);
        runtime.Job("stop", "{" + key + ",\"task_id\":\"" + id + "\"}");
    }
    FixtureSql(db + ".metrics", "UPDATE npm_result_runs SET status='completed' WHERE status='writing'");
    check_review(".terminal", "目标库无法确认");
}
}  // namespace

int main() {
    const std::string db = "/tmp/flowsql-netadapter-web-" + std::to_string(getpid()) + ".db";
    const std::string add =
        R"({"type":"netadapter","name":"edge","role":"source","options":{"backend":"af_packet","interfaces":["test1","test2"]}})";
    TestInterruptedAnalysis(db + ".analysis", add);
    const std::string modify =
        R"({"type":"netadapter","name":"edge","role":"source","options":{"backend":"pfring_classic","interfaces":["test2"],"snaplen":128,"buffer_mib":16,"promiscuous":false}})";
    const std::string remove = R"({"type":"netadapter","name":"edge"})";
    const auto recovery_db = db + ".recovery";
    std::string key, first;
    {
        Runtime runtime(recovery_db);
        runtime.Request("add", add);
        auto job = runtime.Job(
            "create",
            R"({"name":"实时采集","sql_text":"SELECT * FROM netadapter.edge INTO dataframe.live","auto_start":true})");
        key = std::string("\"job_id\":\"") + job["job_id"].GetString() + "\"";
        runtime.Job("start", "{" + key + ",\"revision\":1}");
        first = runtime.AwaitCapture(key, "manual");
    }
    {
        Runtime runtime(recovery_db);
        auto resumed = runtime.AwaitCapture(key, "service_restart");
        assert(resumed != first);
        runtime.Job("stop", "{" + key + ",\"task_id\":\"" + resumed + "\"}");
    }
    {
        Runtime runtime(db + ".retry");
        runtime.Request("add", add);
        auto job = runtime.Job(
            "create",
            R"({"name":"重试采集","sql_text":"SELECT * FROM netadapter.edge INTO dataframe.retried","max_retries":1,"retry_interval_s":1})");
        const auto retry_key = std::string("\"job_id\":\"") + job["job_id"].GetString() + "\"";
        open_failure = ENETDOWN;
        runtime.Job("start", "{" + retry_key + ",\"revision\":1}");
        auto id = runtime.AwaitCapture(retry_key, "retry");
        auto history = runtime.Job("runs", "{" + retry_key + "}");
        assert(history["total"] == 2 && history["items"][0]["evidence"]["method"] == "initial_start");
        assert(history["items"][1]["evidence"]["output"] == "none");
        runtime.Job("stop", "{" + retry_key + ",\"task_id\":\"" + id + "\"}");
    }
    uint64_t domain;
    {
        Runtime runtime(db);
        const auto definitions = runtime.Request("definitions/query", "{}");
        bool found = false;
        for (const auto& def : definitions["definitions"].GetArray()) {
            if (std::string(def["channel_type"].GetString()) != "netadapter") continue;
            found = true;
            assert(def["allowed_roles"].Size() == 1 && std::string(def["allowed_roles"][0].GetString()) == "source");
            assert(def["option_schema"].Size() == 5 && !def["is_finite"].GetBool() && !def["supports_reset"].GetBool());
            assert(def["option_schema"][0]["enum_values"].Size() == 3);
        }
        assert(found);
        runtime.Request("add", add);
        runtime.CheckExecutionPolicy("netadapter.edge", true);
        runtime.CheckExecutionPolicy("custom_live.input", true);
        runtime.CheckExecutionPolicy("finite_capture.input", false);
        runtime.CheckExecutionPolicy("legacy_capture.input", false);
        runtime.Request("add", add, error::CONFLICT);
        auto query = runtime.Request("query", "{}");
        assert(query["channels"].Size() == 1);
        const auto& channel = query["channels"][0];
        assert(!channel["is_finite"].GetBool() && !channel["is_finished"].GetBool());
        assert(!channel["supports_reset"].GetBool() && !channel["in_use"].GetBool());
        const auto& options = channel["option_json"];
        domain = options["observation_domain_id"].GetUint64();
        assert(options["snaplen"].GetUint() == 65535 && options["buffer_mib"].GetUint() == 64);
        runtime.Request(
            "modify",
            R"({"type":"netadapter","name":"edge","role":"source","options":{"backend":"af_packet","interfaces":["test1","test1"]}})",
            error::BAD_REQUEST);
        runtime.Request(
            "modify",
            R"({"type":"netadapter","name":"edge","role":"source","options":{"backend":"af_xdp_copy_skb","interfaces":["test1"]}})",
            error::UNAVAILABLE);
        runtime.Acquire();
        query = runtime.Request("query", "{}");
        assert(query["channels"][0]["in_use"].GetBool());
        runtime.Request("modify", modify, error::CONFLICT);
        runtime.Request("remove", remove, error::CONFLICT);
        query = runtime.Request("query", "{}");
        assert(query["channels"][0]["option_json"]["interfaces"].Size() == 2);
        runtime.Release();
        runtime.Request("modify", modify);
    }
    {
        Runtime runtime(db);
        const auto query = runtime.Request("query", "{}");
        const auto& options = query["channels"][0]["option_json"];
        assert(options["observation_domain_id"].GetUint64() == domain);
        assert(std::string(options["backend"].GetString()) == "pfring_classic");
        assert(options["snaplen"].GetUint() == 128 && options["buffer_mib"].GetUint() == 16);
        assert(!options["promiscuous"].GetBool() && options["interfaces"].Size() == 1);
        runtime.Request("remove", remove);
        assert(runtime.Request("query", "{}")["channels"].Empty());
    }
    assert(unlink(db.c_str()) == 0);
}
