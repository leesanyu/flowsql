// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "workspace_plugin.h"
#include <framework/interfaces/iaccess_tools.h>
#include <framework/interfaces/irouter_handle.h>
#include <rapidjson/document.h>
#include <services/visualization/workflow.h>
#include <chrono>
#include <fstream>
#include <regex>
#include <services/web/exploration_proxy.hpp>
#include <set>
#include "evidence_service.h"

namespace flowsql::workspace {
using namespace dataset;
namespace {
Json Parse(const std::string& text) {
    Json value;
    if (text.size() <= 1048576 && JsonNestingWithin(text, 32)) value.Parse(text.data(), text.size());
    if (!value.IsObject() || value.HasParseError()) throw AccessError("INVALID_REQUEST", "invalid bounded object");
    return value;
}
Json DataCall(const std::string& url, const httplib::Request& req, const std::string& name, const Value& args) {
    if (url.empty()) throw AccessError("SERVICE_NOT_CONFIGURED", "未配置数据服务", 503);
    httplib::Client client(url);
    client.set_connection_timeout(3);
    client.set_read_timeout(35);
    Json body(rapidjson::kObjectType);
    Set(body, "name", name, body.GetAllocator());
    body.AddMember("arguments", Copy(args, body.GetAllocator()), body.GetAllocator());
    auto response = client.Post("/data-access/call", {{"Authorization", req.get_header_value("Authorization")}},
                                Encode(body), "application/json");
    if (!response) throw AccessError("SERVICE_UNAVAILABLE", "数据服务暂不可用", 503);
    auto result = Parse(response->body);
    if (response->status >= 400)
        throw AccessError(Get(result["error"], "code"), Get(result["error"], "message"), response->status);
    return result;
}
Json GetJson(const std::string& url, const std::string& path, const std::string& token) {
    if (url.empty()) throw AccessError("SERVICE_NOT_CONFIGURED", "未配置上游服务", 503);
    httplib::Client client(url);
    client.set_connection_timeout(3);
    client.set_read_timeout(10);
    auto response = client.Get(path, {{"Authorization", "Bearer " + token}});
    if (!response) throw AccessError("SERVICE_UNAVAILABLE", "上游服务暂不可用", 503);
    if (response->status == 401 || response->status == 403)
        throw AccessError("DELEGATION_UNAUTHORIZED", "请管理员检查诊断身份的上游授权", 403);
    if (response->status >= 400) throw AccessError("SERVICE_UNAVAILABLE", "上游服务暂不可用", 503);
    return Parse(response->body);
}
void Failure(httplib::Response& res, const AccessError& error) {
    Json body(rapidjson::kObjectType), detail(rapidjson::kObjectType);
    auto& a = body.GetAllocator();
    Set(detail, "code", error.code, a);
    Set(detail, "message", std::string(error.what()), a);
    body.AddMember("error", Copy(detail, a), a);
    res.status = error.status;
    res.set_content(Encode(body), "application/json");
}
}  // namespace
int WorkspacePlugin::Option(const char* text) {
    rapidjson::Document value;
    value.Parse(text ? text : "{}");
    if (!value.IsObject()) return -1;
    for (const auto& item : value.GetObject()) {
        const std::string key = item.name.GetString();
        if (key == "port" && item.value.IsInt() && item.value.GetInt() > 0 && item.value.GetInt() < 65536)
            port_ = item.value.GetInt();
        else if (!item.value.IsString())
            return -1;
        else if (key == "host")
            host_ = item.value.GetString();
        else if (key == "static_dir")
            static_dir_ = item.value.GetString();
        else if (key == "auth_file")
            auth_file_ = item.value.GetString();
        else if (key == "data_url" || key == "agent_url" || key == "exploration_url") {
            const std::string url = item.value.GetString();
            if (!web::ValidExplorationUpstream(url)) return -1;
            (key == "data_url" ? data_url_ : key == "agent_url" ? agent_url_ : exploration_url_) = url;
        } else
            return -1;
    }
    return 0;
}
httplib::Request WorkspacePlugin::Delegated(const httplib::Request& request, bool agent) {
    if (request.method == "POST") auth_.CheckWriteOrigin(request);
    const auto identity = auth_.Require(request);
    auto delegated = request;
    delegated.headers.erase("Authorization");
    delegated.set_header("Authorization", "Bearer " + (agent ? identity.agent_token : identity.data_token));
    return delegated;
}
void WorkspacePlugin::Bootstrap(const httplib::Request& request, httplib::Response& response) {
    try {
        Json output(rapidjson::kObjectType);
        auto& a = output.GetAllocator();
        output.AddMember("domains", Value(rapidjson::kArrayType), a);
        output.AddMember("capabilities", Value(rapidjson::kArrayType), a);
        output.AddMember("services", Value(rapidjson::kObjectType), a);
        const auto identity = auth_.Configured() ? auth_.Current(request) : std::nullopt;
        Set(output, "auth_state",
            !auth_.Configured() ? "setup_required"
            : identity          ? "authenticated"
                                : "login_required",
            a);
        if (identity) {
            Value principal(rapidjson::kObjectType);
            Set(principal, "id", identity->principal, a);
            Set(principal, "display_name", identity->display_name, a);
            output.AddMember("principal", principal, a);
            auto& services = output["services"];
            auto& capabilities = output["capabilities"];
            Value data(rapidjson::kObjectType), agent(rapidjson::kObjectType);
            try {
                const auto catalog = GetJson(data_url_, "/data-access/tools", identity->data_token);
                if (!catalog.HasMember("tools") || !catalog["tools"].IsArray())
                    throw AccessError("UPSTREAM_PROTOCOL_ERROR", "数据工具目录格式不正确", 502);
                std::set<std::string> available;
                for (const auto& item : catalog["tools"].GetArray()) {
                    if (!item.IsObject() || !item.HasMember("name") || !item["name"].IsString())
                        throw AccessError("UPSTREAM_PROTOCOL_ERROR", "数据工具目录格式不正确", 502);
                    available.insert(Get(item, "name"));
                }
                auto delegated = request;
                delegated.headers.erase("Authorization");
                delegated.set_header("Authorization", "Bearer " + identity->data_token);
                const auto domains = DataCall(data_url_, delegated, "list_access_domains", Parse("{}"));
                if (!domains.HasMember("domains") || !domains["domains"].IsArray())
                    throw AccessError("UPSTREAM_PROTOCOL_ERROR", "数据域目录格式不正确", 502);
                output["domains"].CopyFrom(domains["domains"], a);
                const auto sources = DataCall(data_url_, delegated, "list_sources", Parse(R"({"limit":1})"));
                if (!sources.HasMember("total_sources") || !sources["total_sources"].IsUint64())
                    throw AccessError("UPSTREAM_PROTOCOL_ERROR", "来源目录格式不正确", 502);
                Set(data, "state", "ready", a);
                data.AddMember("source_count", Copy(sources["total_sources"], a), a);
                const auto capability = [&](const char* name, std::initializer_list<const char*> tools) {
                    if (std::all_of(tools.begin(), tools.end(),
                                    [&](const auto* tool) { return available.count(tool); }))
                        capabilities.PushBack(Value(name, a), a);
                };
                capability("sources", {"list_sources", "describe_source"});
                capability("read_evidence", {"get_evidence"});
                capability("read_reports", {"list_artifacts", "get_report"});
                capability("write_reports", {"save_report"});
            } catch (const AccessError& error) {
                Set(data, "state", error.status == 401 || error.status == 403 ? "unauthorized" : "unavailable", a);
                Set(data, "code", error.code, a);
            }
            try {
                const auto skills = GetJson(agent_url_, "/skills", identity->agent_token);
                if (!skills.HasMember("items") || !skills["items"].IsArray())
                    throw AccessError("UPSTREAM_PROTOCOL_ERROR", "Agent方法目录格式不正确", 502);
                Set(agent, "state", "ready", a);
                capabilities.PushBack(Value("investigate", a), a).PushBack(Value("skills", a), a);
            } catch (const AccessError& error) {
                Set(agent, "state", error.status == 401 || error.status == 403 ? "unauthorized" : "unavailable", a);
                Set(agent, "code", error.code, a);
            }
            services.AddMember("data", data, a).AddMember("agent", agent, a);
        }
        response.set_content(Encode(output), "application/json");
    } catch (const AuthError& error) {
        Failure(response, AccessError(error.code, error.what(), error.status));
    }
}
void WorkspacePlugin::Proxy(const httplib::Request& original, httplib::Response& res) {
    try {
        const bool agent = original.path.rfind("/agent/", 0) == 0;
        const auto req = Delegated(original, agent);
        if (web::IsExplorationPath(req.path)) {
            web::ProxyExploration(exploration_url_, req, res);
            return;
        }
        if (!agent && req.path == "/data-access/call") {
            try {
                const auto body = Parse(req.body);
                const std::set<std::string> allowed = {
                    "save_evidence",       "get_evidence",       "list_artifacts",         "save_report",
                    "save_task_report",    "get_report",         "get_artifact_operation", "save_selection",
                    "get_selection",       "get_artifact_image", "export_report",          "cancel_artifact_export",
                    "read_artifact_export"};
                if (!allowed.count(Get(body, "name")))
                    throw AccessError("FORBIDDEN", "工作台不开放通用数据执行入口", 403);
            } catch (const AccessError& e) {
                Failure(res, e);
                return;
            }
        }
        const auto& upstream = agent ? agent_url_ : data_url_;
        if (upstream.empty()) {
            res.status = 503;
            res.set_content(R"({"error":{"code":"SERVICE_NOT_CONFIGURED"}})", "application/json");
            return;
        }
        httplib::Client client(upstream);
        client.set_connection_timeout(3);
        client.set_read_timeout(65);
        client.set_write_timeout(5);
        httplib::Request forward;
        forward.method = req.method;
        forward.path = agent ? req.target.substr(6) : req.target;
        forward.body = req.body;
        for (const auto* name : {"Authorization", "Accept", "Content-Type", "Last-Event-ID"})
            if (req.has_header(name)) forward.set_header(name, req.get_header_value(name));
        auto response = client.send(forward);
        if (!response) {
            res.status = 503;
            res.set_content(R"({"error":{"code":"SERVICE_UNAVAILABLE"}})", "application/json");
            return;
        }
        res.status = response->status;
        res.body = response->body;
        res.set_header("Content-Type", response->get_header_value("Content-Type"));
        res.set_header("Cache-Control", "no-store");
    } catch (const AuthError& error) {
        Failure(res, AccessError(error.code, error.what(), error.status));
    }
}
void WorkspacePlugin::Sources(const httplib::Request& original, httplib::Response& res) {
    try {
        const auto req = Delegated(original);
        const auto args = Parse(req.body);
        Json result;
        if (req.path == "/workspace/evidence/compute" || req.path == "/workspace/selection") {
            const ArtifactRead read = [&](const std::string& tool, const Value& arguments) {
                return DataCall(data_url_, req, tool, arguments);
            };
            result = req.path == "/workspace/selection" ? BindSelection(args, read) : ComputeEvidence(args, read);
        } else if (req.path == "/workspace/handoff") {
            const auto id = Get(args, "source_id"), revision = Get(args, "schema_revision");
            if (!std::regex_match(id, std::regex("[a-f0-9]{64}")))
                throw AccessError("INVALID_REQUEST", "无效的探索来源身份");
            httplib::Client exploration(exploration_url_);
            exploration.set_connection_timeout(3);
            exploration.set_read_timeout(10);
            auto response = exploration.Get("/api/visualization/sources/" + id);
            if (!response || response->status != 200)
                throw AccessError("SOURCE_UNAVAILABLE", "原探索来源不可用，请刷新来源", 503);
            auto source = Parse(response->body);
            if (Get(source, "schema_revision") != revision)
                throw AccessError("SCHEMA_CHANGED", "探索字段结构已变化；原上下文已保留，请重新绘图", 409);
            if (Get(source, "kind") == "dataframe")
                throw AccessError("SNAPSHOT_REACQUIRE_REQUIRED", "快照不能自动替换；请重新取样或阅读已存证据", 409);
            auto describe = Parse("{}");
            if (!args.HasMember("source_ref")) throw AccessError("INVALID_REQUEST", "需要受控来源引用");
            describe.AddMember("source_ref", Copy(args["source_ref"], describe.GetAllocator()),
                               describe.GetAllocator());
            auto descriptor = DataCall(data_url_, req, "describe_source", describe);
            const auto& left = source["access_locator"];
            const auto& right = descriptor["locator"];
            const auto identity = [](const Value& locator, const char* key) {
                const auto value = Get(locator, key);
                return std::string(key) == "schema" && Get(locator, "type") == "sqlite" && value.empty()
                           ? std::string("main")
                           : value;
            };
            for (const auto* key : {"kind", "type", "name", "table", "schema", "database"})
                if (identity(left, key) != identity(right, key))
                    throw AccessError("SOURCE_MISMATCH", "探索与诊断来源身份不一致", 409);
            result.SetObject();
            result.AddMember("source", Copy(source, result.GetAllocator()), result.GetAllocator());
            result.AddMember("descriptor", Copy(descriptor, result.GetAllocator()), result.GetAllocator());
        } else if (req.path == "/workspace/sources")
            result = DataCall(data_url_, req, "list_sources", args);
        else if (req.path == "/workspace/describe")
            result = DataCall(data_url_, req, "describe_source", args);
        else {
            // Enumerate run identities only; no browser-provided workflow reaches F1.
            const auto description = DataCall(data_url_, req, "describe_source", args);
            std::string field;
            if (description["description"].HasMember("fields"))
                for (const auto& item : description["description"]["fields"].GetArray())
                    if (Get(item, "name") == "__npm_run_id") field = Get(item, "field_id");
            if (field.empty()) throw AccessError("DNS_SOURCE_REQUIRED", "请选择含运行批次的公开DNS结果关系", 422);
            auto query = Parse(
                R"({"request_id":"","source_ref":{},"workflow":[{"type":"view","query":[{"op":"aggregate","groupBy":[],"measures":[{"field":"*","agg":"count","asFieldKey":"rows"}]}]}]})");
            auto& a = query.GetAllocator();
            Set(query, "request_id", "workspace.runs." + Token(), a);
            query["source_ref"].CopyFrom(description["source_ref"], a);
            query["workflow"][0]["query"][0]["groupBy"].PushBack(Value(field.c_str(), a), a);
            auto operation = DataCall(data_url_, req, "query", query);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(35);
            while (Get(operation, "status") == "queued" || Get(operation, "status") == "running") {
                if (std::chrono::steady_clock::now() >= deadline) throw AccessError("TIMEOUT", "批次枚举超时", 408);
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                auto status = Parse("{}");
                Set(status, "request_id", Get(query, "request_id"), status.GetAllocator());
                operation = DataCall(data_url_, req, "get_operation", status);
            }
            if (Get(operation, "status") != "completed")
                throw AccessError("RUN_DISCOVERY_FAILED", Get(operation, "error_code"), 422);
            auto read = Parse(R"({"offset":0,"limit":1000})");
            Set(read, "result_ref", Get(operation, "result_ref"), read.GetAllocator());
            result = DataCall(data_url_, req, "read_result", read);
        }
        res.set_content(Encode(result), "application/json");
    } catch (const AuthError& error) {
        Failure(res, AccessError(error.code, error.what(), error.status));
    } catch (const AccessError& e) {
        Failure(res, e);
    } catch (const visualization::QueryFailure& e) {
        Failure(res, AccessError(e.code, e.what(), 422));
    }
}
int WorkspacePlugin::Start() {
    std::ifstream settings(static_dir_ + "/config.json");
    if (!settings) return -1;
    const std::string text((std::istreambuf_iterator<char>(settings)), std::istreambuf_iterator<char>());
    try {
        auth_.Load(auth_file_);
        const auto configuration = Parse(text);
        if (!configuration.HasMember("trusted_origins") || !configuration["trusted_origins"].IsArray()) return -1;
        for (const auto& origin : configuration["trusted_origins"].GetArray()) {
            if (!origin.IsString() ||
                !std::regex_match(origin.GetString(), std::regex(R"(https?://[A-Za-z0-9.-]+(:[0-9]{1,5})?)")))
                return -1;
            frame_ancestors_ += " " + std::string(origin.GetString());
        }
    } catch (const AuthError& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return -1;
    } catch (const AccessError&) {
        return -1;
    }
    server_.set_payload_max_length(1024 * 1024);
    server_.new_task_queue = [] { return new httplib::ThreadPool(8); };
    server_.set_pre_routing_handler([this](const auto&, auto& res) {
        res.set_header("Content-Security-Policy", frame_ancestors_);
        res.set_header("Referrer-Policy", "no-referrer");
        res.set_header("Cache-Control", "no-store");
        return httplib::Server::HandlerResponse::Unhandled;
    });
    server_.Get("/workspace/health",
                [](const auto&, auto& res) { res.set_content(R"({"status":"ready"})", "application/json"); });
    server_.Get("/workspace/bootstrap", [this](const auto& req, auto& res) { Bootstrap(req, res); });
    server_.Post(R"(/workspace/(login|logout))", [this](const auto& req, auto& res) {
        try {
            if (req.path == "/workspace/login")
                auth_.Login(req, res);
            else
                auth_.Logout(req, res);
        } catch (const AuthError& error) {
            Failure(res, AccessError(error.code, error.what(), error.status));
        }
    });
    server_.Get(R"(/agent/(health|skills(/[^/]+)?|sessions(/[^/]+(/(events|activities))?)?))",
                [this](const auto& req, auto& res) { Proxy(req, res); });
    server_.Post(R"(/(agent/sessions(/[^/]+/(messages|continue|pause|cancel))?|data-access/call))",
                 [this](const auto& req, auto& res) { Proxy(req, res); });
    server_.Post(R"(/workspace/(sources|describe|runs|handoff|selection|evidence/compute))",
                 [this](const auto& req, auto& res) { Sources(req, res); });
    server_.Get(R"(/(exploration(/.*)?|api/visualization/.*))",
                [this](const auto& req, auto& res) { Proxy(req, res); });
    server_.Post(R"(/api/visualization/.*)", [this](const auto& req, auto& res) { Proxy(req, res); });
    if (!server_.set_mount_point("/diagnosis", static_dir_)) return -1;
    if (!server_.bind_to_port(host_, port_)) return -1;
    thread_ = std::thread([this] { server_.listen_after_bind(); });
    return 0;
}
int WorkspacePlugin::Stop() {
    server_.stop();
    if (thread_.joinable()) thread_.join();
    return 0;
}
}  // namespace flowsql::workspace
BEGIN_PLUGIN_REGIST(flowsql::workspace::WorkspacePlugin)
____INTERFACE(flowsql::IID_PLUGIN, flowsql::IPlugin)
____INTERFACE(flowsql::IID_PLUGIN_EXTERNAL_ENTRY, flowsql::IPlugin)
END_PLUGIN_REGIST()
