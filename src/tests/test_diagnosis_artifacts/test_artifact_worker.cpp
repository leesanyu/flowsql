// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <services/diagnosis_artifacts/artifact_plugin.h>
#include <services/diagnosis_artifacts/artifact_renderer.h>
#include <signal.h>
#include <unistd.h>
#include <cassert>
#include <fstream>
#include <thread>

using namespace flowsql;
using namespace flowsql::dataset;
using namespace flowsql::artifacts;
Json Parse(const std::string& text) {
    Json value;
    value.Parse(text.data(), text.size());
    assert(!value.HasParseError());
    return value;
}
template <class F>
void Error(const char* code, F action) {
    bool rejected = false;
    try {
        action();
    } catch (const AccessError& e) {
        rejected = e.code == code;
    }
    assert(rejected);
}
template <class F>
void Wait(F condition) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!condition()) {
        assert(std::chrono::steady_clock::now() < until);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
class Gateway : public IAccessGateway {
    Json Invoke(const std::string&, const std::string&, const Value&) override {
        assert(false && "export must not access source gateway");
        return Json();
    }
};
class Querier : public IQuerier {
 public:
    Gateway gateway;
    int Traverse(const Guid&, fntraverse) override { return 0; }
    void* First(const Guid& iid) override {
        return std::memcmp(&iid, &IID_ACCESS_GATEWAY, sizeof(Guid)) == 0 ? &gateway : nullptr;
    }
};
bool NotLive(pid_t pid) {
    std::ifstream status("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    std::getline(status, line);
    return line.empty() || line.substr(line.find_last_of(')') + 2, 1) == "Z";
}
int main() {
    char directory[] = "/tmp/flowsql-artifact-worker-XXXXXX";
    assert(mkdtemp(directory));
    const std::string root = directory;
    const auto script = root + "/probe.mjs";
    std::ofstream(script) << "setInterval(()=>{},1000)";
    const auto empty = Parse("{}");
    Error("RENDER_TIMEOUT", [&] { RunArtifactRenderer(script, empty, {100, 1024, 192, nullptr}); });
    std::atomic<bool> cancel{false};
    std::thread trigger([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        cancel = true;
    });
    Error("EXPORT_CANCELLED", [&] { RunArtifactRenderer(script, empty, {3000, 1024, 192, &cancel}); });
    trigger.join();
    std::ofstream(script) << "for await(const chunk of "
                             "process.stdin){};process.stdout.write(JSON.stringify({data_base64:'x'.repeat(10000)}))";
    Error("RENDER_LIMIT", [&] { RunArtifactRenderer(script, empty, {3000, 1024, 192, nullptr}); });
    std::ofstream(script) << "for await(const chunk of "
                             "process.stdin){};process.stdout.write(JSON.stringify({error:{code:'EXPORT_LIMIT',message:"
                             "'bounded'}}));process.exitCode=1";
    Error("EXPORT_LIMIT", [&] { RunArtifactRenderer(script, empty, {3000, 1024, 192, nullptr}); });
    assert(setenv("FLOWSQL_PRIVATE_RENDER_TEST", "must-not-be-inherited", 1) == 0);
    std::ofstream(script)
        << "for await(const chunk of "
           "process.stdin){};process.stdout.write(JSON.stringify({data_base64:process.env.FLOWSQL_PRIVATE_RENDER_TEST?"
           "'leaked':'isolated'}))";
    assert(Get(RunArtifactRenderer(script, empty, {3000, 1024, 192, nullptr}), "data_base64") == "isolated");
    unsetenv("FLOWSQL_PRIVATE_RENDER_TEST");
    auto report = Parse(
        R"({"request_id":"report","expected_revision":0,"report":{"title":"原报告","context":{"revision":"ctx","purpose":"lifecycle","observation":"historical"},"evidence_ids":[],"blocks":[{"block_id":"text","kind":"text","text":"unchanged","evidence_ids":[]}],"findings":[],"author":{"kind":"program"}}})");
    auto args = Parse(R"({"request_id":"cancel-running","report_id":"","revision":1,"format":"markdown"})");
    {
        ArtifactStore store(root + "/state.db");
        Set(args, "report_id", Get(store.SaveReport("alice", report, Quota{}), "report_id"), args.GetAllocator());
    }
    const auto marker = root + "/children";
    // Both parent and descendant stay alive until the runner cancels their group.
    std::ofstream worker(root + "/export.mjs");
    worker << "import{spawn}from'node:child_process';import{writeFileSync}from'node:fs';const "
              "child=spawn(process.execPath,['-e','setInterval(()=>{},1000)'],{stdio:'ignore'});writeFileSync('"
           << marker << "',process.pid+','+child.pid);setInterval(()=>{},1000)";
    worker.close();
    auto config = Parse(
        R"({"state_path":"","contract_file":"","web_root":"","subjects":[{"principal":"alice","permissions":["read","write"]},{"principal":"bob","permissions":["read"]}]})");
    Set(config, "state_path", root + "/state.db", config.GetAllocator());
    Set(config, "contract_file", std::string(FLOWSQL_SOURCE_DIR) + "/../config/diagnosis-artifacts/api.schema.json",
        config.GetAllocator());
    Set(config, "web_root", root, config.GetAllocator());
    std::ofstream(root + "/config.json") << Canonical(config);
    ArtifactPlugin plugin;
    Querier querier;
    assert(plugin.Option(("config_file=" + root + "/config.json").c_str()) == 0);
    assert(plugin.Load(&querier) == 0);
    assert(plugin.Start() == 0);
    auto operation = plugin.Invoke("alice", "export_report", args);
    assert(Get(operation, "operation_id") == Get(plugin.Invoke("alice", "export_report", args), "operation_id"));
    Wait([&] { return std::ifstream(marker).good(); });
    auto identity = Parse("{}");
    Set(identity, "operation_id", Get(operation, "operation_id"), identity.GetAllocator());
    Error("NOT_FOUND", [&] { plugin.Invoke("bob", "cancel_artifact_export", identity); });
    Error("NOT_FOUND", [&] { plugin.Invoke("bob", "read_artifact_export", identity); });
    Error("FORBIDDEN", [&] { plugin.Invoke("unknown", "export_report", args); });
    auto status = Parse(R"({"request_id":"cancel-running"})");
    assert(Get(plugin.Invoke("alice", "cancel_artifact_export", identity), "status") == "cancelling");
    Wait([&] { return Get(plugin.Invoke("alice", "get_artifact_operation", status), "status") == "cancelled"; });
    std::string pids;
    std::getline(std::ifstream(marker), pids);
    const auto split = pids.find(',');
    const auto parent = std::stoi(pids.substr(0, split)), descendant = std::stoi(pids.substr(split + 1));
    Wait([&] { return NotLive(parent) && NotLive(descendant); });
    std::ofstream(root + "/export.mjs") << "for await(const chunk of "
                                           "process.stdin){};process.stdout.write(JSON.stringify({error:{code:'EXPORT_"
                                           "LIMIT',message:'bounded'}}));process.exitCode=1";
    Set(args, "request_id", "failed", args.GetAllocator());
    plugin.Invoke("alice", "export_report", args);
    Set(status, "request_id", "failed", status.GetAllocator());
    Wait([&] { return Get(plugin.Invoke("alice", "get_artifact_operation", status), "status") == "failed"; });
    assert(Get(plugin.Invoke("alice", "get_artifact_operation", status), "error_code") == "EXPORT_LIMIT");
    std::ofstream(root + "/export.mjs") << "setInterval(()=>{},1000)";
    Set(args, "request_id", "stop-running", args.GetAllocator());
    plugin.Invoke("alice", "export_report", args);
    Set(status, "request_id", "stop-running", status.GetAllocator());
    Wait([&] { return Get(plugin.Invoke("alice", "get_artifact_operation", status), "status") == "running"; });
    Set(args, "request_id", "stop-queued", args.GetAllocator());
    plugin.Invoke("alice", "export_report", args);
    const auto before = std::chrono::steady_clock::now();
    plugin.Stop();
    assert(std::chrono::steady_clock::now() - before < std::chrono::seconds(2));
    assert(plugin.Start() == 0);
    for (const auto* request : {"stop-running", "stop-queued"}) {
        Set(status, "request_id", request, status.GetAllocator());
        assert(Get(plugin.Invoke("alice", "get_artifact_operation", status), "status") == "interrupted");
    }
    auto read = Parse("{}");
    Set(read, "report_id", Get(args, "report_id"), read.GetAllocator());
    assert(Get(plugin.Invoke("alice", "get_report", read), "title") == "原报告");
    plugin.Stop();
    std::puts("[PASS] worker cancellation, process groups, timeout, output bounds, sanitized environment and restart");
}
