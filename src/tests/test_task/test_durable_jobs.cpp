// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <framework/interfaces/ischeduler_control_service.h>
#include <services/task/task_plugin.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cassert>
#include <chrono>
#include <common/channel_dataset.hpp>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>

using namespace flowsql;
using namespace flowsql::dataset;

class Scheduler : public ISchedulerControlService {
 public:
    std::atomic<int> dispatched{0}, controls{0};
    std::atomic<bool> lose_response{false}, query_unavailable{false};
    std::atomic<bool> block_next_validation{false}, validation_entered{false}, release_validation{false};
    std::mutex mutex;
    std::map<std::string, std::string> runtimes;
    void Finish(const std::string& id, const std::string& status) {
        std::lock_guard<std::mutex> lock(mutex);
        runtimes.at(id) = status;
    }
    int Dispatch(const std::string& text, std::string* response) {
        Json request;
        request.Parse(text.c_str());
        const auto id = Get(request, "runtime_task_id");
        assert(!id.empty());
        ++dispatched;
        {
            std::lock_guard<std::mutex> lock(mutex);
            assert(runtimes.emplace(id, "running").second);
        }
        *response = "{\"runtime_task_id\":\"" + id + "\",\"status\":\"submitted\"}";
        if (lose_response.exchange(false)) {
            response->clear();
            return error::UNAVAILABLE;
        }
        return 0;
    }
    int Query(const std::string& text, std::string* response) {
        if (query_unavailable.load()) return error::UNAVAILABLE;
        Json request;
        request.Parse(text.c_str());
        const auto id = Get(request, "runtime_task_id", Get(request, "task_id"));
        std::lock_guard<std::mutex> lock(mutex);
        auto it = runtimes.find(id);
        if (it == runtimes.end()) return error::NOT_FOUND;
        *response = "{\"status\":\"" + it->second + "\"}";
        if (it->second == "temporary")
            *response =
                R"({"status":"failed","error_code":"SOURCE_TEMPORARY_UNAVAILABLE","error_stage":"source_open","error_message":"unavailable"})";
        return 0;
    }
    int Control(const std::string& text, std::string* response) {
        Json request;
        request.Parse(text.c_str());
        const auto id = Get(request, "runtime_task_id", Get(request, "task_id"));
        {
            std::lock_guard<std::mutex> lock(mutex);
            runtimes.at(id) = "stopping";
        }
        ++controls;
        return Query(text, response);
    }
    int32_t ClassifySql(const std::string& text, std::string* response) override {
        Json request;
        request.Parse(text.c_str());
        assert(request["require_continuous"].GetBool());
        if (block_next_validation.exchange(false)) {
            validation_entered = true;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!release_validation.load()) {
                assert(std::chrono::steady_clock::now() < end);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        const auto sql = Get(request, "sql");
        assert(sql.back() != ';');
        const bool continuous = sql.find("continuous") != std::string::npos || sql.find("poll") != std::string::npos;
        *response = std::string("{\"task_kind\":\"") + (sql.find("stream.") != std::string::npos ? "stream" : "batch") +
                    "\",\"continuous\":" + (continuous ? "true" : "false") +
                    ",\"bindings\":{\"sources\":[\"fixture\"]}}";
        if (request.HasMember("previous_run") && sql.find("capture.") != std::string::npos) {
            response->pop_back();
            *response += R"(,"recovery":{"method":"live_capture","output":"isolated","gap":true}})";
        }
        return 0;
    }
    int32_t SubmitBatch(const std::string& r, std::string* s) override { return Dispatch(r, s); }
    int32_t QueryBatchStatus(const std::string& r, std::string* s) override { return Query(r, s); }
    int32_t StopBatch(const std::string& r, std::string* s) override { return Control(r, s); }
    int32_t QueryTaskResults(const std::string&, std::string*) override { return error::NOT_FOUND; }
    int32_t ExecuteBatch(const std::string&, std::string*) override {
        assert(false);
        return error::INTERNAL_ERROR;
    }
    int32_t ExecuteStream(const std::string& r, std::string* s) override { return Dispatch(r, s); }
    int32_t StopStream(const std::string& r, std::string* s) override { return Control(r, s); }
    int32_t QueryStreamStatus(const std::string& r, std::string* s) override { return Query(r, s); }
};
class Querier : public IQuerier {
 public:
    Scheduler scheduler;
    void* First(const Guid& id) override {
        return std::memcmp(&id, &IID_SCHEDULER_CONTROL_SERVICE, sizeof(Guid)) == 0 ? &scheduler : nullptr;
    }
    int Traverse(const Guid& id, fntraverse fn) override {
        auto* p = First(id);
        return p ? fn(p) : 0;
    }
};
Json Call(task::TaskPlugin& plugin, const std::string& operation, const std::string& request, int expected = 0) {
    std::string response;
    int rc = 999;
    plugin.EnumRoutes([&](const auto& route) {
        if (route.uri == (operation.front() == '/' ? operation : "/tasks/jobs/" + operation))
            rc = route.handler(route.uri, request, response);
    });
    if (rc != expected) std::cerr << operation << " " << rc << " " << response << '\n';
    assert(rc == expected);
    Json result;
    result.Parse(response.c_str());
    assert(!result.HasParseError() && result.IsObject());
    return result;
}
int main() {
    char directory[] = "/tmp/flowsql-durable-jobs-XXXXXX";
    assert(mkdtemp(directory));
    const auto db = std::string(directory) + "/task_store.db";
    Querier querier;
    std::atomic<int64_t> clock{1000};
    task::TaskPlugin plugin([&] { return clock.load(); });
    assert(plugin.Option(("db_path=" + db).c_str()) == 0);
    assert(plugin.Load(&querier) == 0 && plugin.Start() == 0);
    for (const auto* sql :
         {"SELECT * FROM dataframe.finite", "SELECT * FROM pcapfile.finite", "SELECT * FROM stream.finite",
          "EXPLAIN SELECT * FROM stream.continuous", "DESC dataframe.finite",
          "SELECT * FROM stream.continuous;SELECT * FROM stream.continuous"}) {
        Json req(rapidjson::kObjectType);
        Set(req, "name", "rejected", req.GetAllocator());
        Set(req, "sql_text", sql, req.GetAllocator());
        Call(plugin, "create", Encode(req), error::BAD_REQUEST);
    }
    Call(plugin, "create", R"({"name":" ","sql_text":"SELECT * FROM stream.continuous"})", error::BAD_REQUEST);
    Call(plugin, "create", R"({"name":"bad","sql_text":"SELECT * FROM stream.continuous","timeout_s":-1})",
         error::BAD_REQUEST);
    Call(plugin, "create", R"({"name":"bad","sql_text":"SELECT * FROM stream.continuous","execution_kind":"group"})",
         error::BAD_REQUEST);
    for (const auto* policy : {R"("auto_start":1)", R"("max_retries":-1)", R"("max_retries":2)",
                               R"("max_retries":1,"retry_interval_s":0)", R"("retry_interval_s":0.5)"})
        Call(plugin, "create",
             std::string(R"({"name":"bad-policy","sql_text":"SELECT * FROM capture.continuous",)") + policy + "}",
             error::BAD_REQUEST);
    auto created = Call(plugin, "create",
                        R"({"name":"  流量监控  ","sql_text":"SELECT * FROM stream.continuous;\n","timeout_s":0})");
    assert(Get(created, "name") == "流量监控");
    assert(Get(created, "sql_text") == "SELECT * FROM stream.continuous;\n");
    const auto id = Get(created, "job_id");
    const auto key = "\"job_id\":\"" + id + "\"";
    assert(created["revision"].GetInt64() == 1 && Get(created, "state") == "never_started");
    Call(plugin, "create", R"({"name":"流量监控","sql_text":"SELECT * FROM stream.continuous"})", error::CONFLICT);
    auto list = Call(plugin, "list", R"({"search":"监控","page":1,"page_size":10})");
    assert(list["total"].GetInt64() == 1 && list["items"].Size() == 1);
    Call(plugin, "list", R"({"page":0})", error::BAD_REQUEST);
    Call(plugin, "detail", "{" + key + "}");
    auto updated =
        Call(plugin, "update",
             "{" + key +
                 R"(,"revision":1,"name":"监控 60 秒","sql_text":"SELECT * FROM stream.continuous","timeout_s":60})");
    assert(updated["revision"].GetInt64() == 2 && updated["timeout_s"].GetInt() == 60);
    Call(plugin, "update", "{" + key + R"(,"revision":1,"name":"旧","sql_text":"SELECT * FROM stream.continuous"})",
         error::CONFLICT);
    assert(querier.scheduler.dispatched == 0);
    assert(plugin.Stop() == 0 && plugin.Start() == 0);
    auto detail = Call(plugin, "detail", "{" + key + "}");
    assert(detail["revision"].GetInt64() == 2 && Get(detail, "name") == "监控 60 秒");
    sqlite3* lock = nullptr;
    assert(sqlite3_open(db.c_str(), &lock) == SQLITE_OK);
    assert(sqlite3_exec(lock, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
    Call(plugin, "create", R"({"name":"storage-failure","sql_text":"SELECT * FROM stream.continuous"})",
         error::INTERNAL_ERROR);
    assert(sqlite3_exec(lock, "ROLLBACK", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(lock);
    Call(plugin, "delete", "{" + key + ",\"revision\":1}", error::CONFLICT);
    Call(plugin, "delete", "{" + key + ",\"revision\":2}");
    Call(plugin, "detail", "{" + key + "}", error::NOT_FOUND);
    assert(querier.scheduler.dispatched == 0);

    auto job = Call(plugin, "create", R"({"name":"并发监控","sql_text":"SELECT * FROM stream.continuous"})");
    const auto job_id = Get(job, "job_id");
    const auto identity = "\"job_id\":\"" + job_id + "\"";
    const auto start = "{" + identity + ",\"revision\":1}";
    std::atomic<int> accepted{0}, conflicts{0};
    std::vector<std::thread> requests;
    for (int i = 0; i < 12; ++i)
        requests.emplace_back([&] {
            plugin.EnumRoutes([&](const auto& route) {
                if (route.uri != "/tasks/jobs/start") return;
                std::string reply;
                const auto rc = route.handler(route.uri, start, reply);
                if (rc == 0)
                    ++accepted;
                else {
                    assert(rc == error::CONFLICT);
                    ++conflicts;
                }
            });
        });
    for (auto& request : requests) request.join();
    assert(accepted == 1 && conflicts == 11 && querier.scheduler.dispatched == 1);
    auto running = Call(plugin, "detail", "{" + identity + "}");
    const auto first = Get(running, "active_task_id");
    assert(!first.empty() && Get(running, "state") == "running");
    Call(plugin, "update",
         "{" + identity + R"(,"revision":1,"name":"新","sql_text":"SELECT * FROM stream.continuous"})",
         error::CONFLICT);
    Call(plugin, "delete", start, error::CONFLICT);
    Call(plugin, "cancel", "{" + identity + ",\"task_id\":\"" + first + "\"}", error::BAD_REQUEST);
    Call(plugin, "/tasks/cancel", "{\"task_id\":\"" + first + "\"}", error::BAD_REQUEST);
    auto stopping = Call(plugin, "stop", "{" + identity + ",\"task_id\":\"" + first + "\"}");
    assert(Get(stopping, "state") == "stopping" && Get(stopping, "active_task_id") == first);
    Call(plugin, "start", start, error::CONFLICT);
    querier.scheduler.Finish(first, "stopped");
    auto ended = Call(plugin, "detail", "{" + identity + "}");
    assert(ended["can_start"].GetBool() && Get(ended, "state") == "stopped");
    const auto next = Get(Call(plugin, "start", start), "task_id");
    const auto controls_before = querier.scheduler.controls.load();
    Call(plugin, "stop", "{" + identity + ",\"task_id\":\"" + first + "\"}", error::CONFLICT);
    assert(querier.scheduler.controls == controls_before);
    assert(Get(Call(plugin, "detail", "{" + identity + "}"), "active_task_id") == next);
    auto batch = Call(plugin, "create", R"({"name":"响应丢失","sql_text":"SELECT * FROM capture.continuous"})");
    const auto batch_key = "\"job_id\":\"" + Get(batch, "job_id") + "\"";
    const auto batch_start = "{" + batch_key + ",\"revision\":1}";
    querier.scheduler.lose_response = true;
    querier.scheduler.query_unavailable = true;
    auto uncertain = Call(plugin, "start", batch_start, error::UNAVAILABLE);
    const auto uncertain_id = Get(uncertain, "task_id");
    assert(!uncertain_id.empty() && Get(uncertain, "state") == "reconciliation_pending");
    const auto dispatches = querier.scheduler.dispatched.load();
    Call(plugin, "start", batch_start, error::CONFLICT);
    Call(plugin, "delete", batch_start, error::CONFLICT);
    Call(plugin, "/tasks/cancel", "{\"task_id\":\"" + uncertain_id + "\"}", error::CONFLICT);
    assert(querier.scheduler.dispatched == dispatches);
    querier.scheduler.query_unavailable = false;
    auto reconciled = Call(plugin, "detail", "{" + batch_key + "}");
    assert(Get(reconciled, "active_task_id") == uncertain_id && Get(reconciled, "state") == "running");
    assert(querier.scheduler.dispatched == dispatches);
    Call(plugin, "/tasks/cancel", "{\"task_id\":\"" + uncertain_id + "\"}");
    auto cancelling = Call(plugin, "detail", "{" + batch_key + "}");
    assert(Get(cancelling, "state") == "cancelling" && !cancelling["can_edit"].GetBool());
    querier.scheduler.Finish(uncertain_id, "cancelled");
    assert(Get(Call(plugin, "detail", "{" + batch_key + "}"), "state") == "cancelled");
    assert(querier.scheduler.dispatched == dispatches);

    auto racing = Call(plugin, "create", R"({"name":"启动与编辑竞争","sql_text":"SELECT * FROM capture.continuous"})");
    const auto racing_key = "\"job_id\":\"" + Get(racing, "job_id") + "\"";
    auto& scheduler = querier.scheduler;
    scheduler.block_next_validation = true;
    std::thread starting([&] { Call(plugin, "start", "{" + racing_key + ",\"revision\":1}", error::CONFLICT); });
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!scheduler.validation_entered.load()) {
        assert(std::chrono::steady_clock::now() < end);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Call(plugin, "update",
         "{" + racing_key +
             R"(,"revision":1,"name":"修改已完成","sql_text":"SELECT * FROM capture.continuous","timeout_s":60})");
    scheduler.release_validation = true;
    starting.join();
    assert(scheduler.dispatched == dispatches);

    // Background synchronization is observable through ITaskStore alone, without a page/detail request.
    auto await_status = [&](const std::string& id, TaskStatus expected) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        TaskRecord record;
        do {
            assert(plugin.GetTask(id, &record) == 0);
            if (record.status == expected) return record;
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (true);
    };
    scheduler.Finish(next, "stopped");
    await_status(next, TaskStatus::kStopped);
    auto background =
        Call(plugin, "start", "{" + batch_key + ",\"revision\":1,\"acknowledged_task_id\":\"" + uncertain_id + "\"}");
    const auto background_id = Get(background, "task_id");
    scheduler.Finish(background_id, "completed");
    await_status(background_id, TaskStatus::kCompleted);
    auto history = Call(plugin, "runs", "{" + batch_key + "}");
    assert(history["total"].GetInt64() == 2);
    assert(Get(history["items"][0]["task"], "status") == "completed");
    assert(history["items"][0]["bindings"].IsObject());
    const auto live = Get(Call(plugin, "start", batch_start), "task_id");
    const auto before_restart = scheduler.dispatched.load();
    assert(plugin.Stop() == 0 && plugin.Start() == 0);
    assert(Get(Call(plugin, "detail", "{" + batch_key + "}"), "active_task_id") == live);
    assert(scheduler.dispatched == before_restart);
    scheduler.query_unavailable = true;
    {
        std::lock_guard<std::mutex> lock(scheduler.mutex);
        scheduler.runtimes.erase(live);
    }
    assert(plugin.Stop() == 0 && plugin.Start() == 0);
    auto unavailable = Call(plugin, "detail", "{" + batch_key + "}");
    assert(Get(unavailable, "state") == "reconciliation_pending" && !unavailable["can_start"].GetBool());
    scheduler.query_unavailable = false;
    auto interrupted = await_status(live, TaskStatus::kFailed);
    assert(interrupted.error_code == "PROCESS_RESTART" && scheduler.dispatched == before_restart);
    assert(Get(Call(plugin, "detail", "{" + batch_key + "}"), "state") == "interrupted");
    Call(plugin, "/tasks/delete", "{\"task_id\":\"" + live + "\"}");
    assert(Get(Call(plugin, "detail", "{" + batch_key + "}"), "last_task_id") == background_id);
    Call(plugin, "/tasks/delete", "{\"task_id\":\"" + background_id + "\"}");
    Call(plugin, "/tasks/delete", "{\"task_id\":\"" + uncertain_id + "\"}");
    auto cleared = Call(plugin, "detail", "{" + batch_key + "}");
    assert(Get(cleared, "state") == "history_cleared" && cleared["can_start"].GetBool());
    auto timed =
        Call(plugin, "create", R"({"name":"Stream 超时","sql_text":"SELECT * FROM stream.continuous","timeout_s":1})");
    const auto timed_key = "\"job_id\":\"" + Get(timed, "job_id") + "\"";
    const auto timed_id = Get(Call(plugin, "start", "{" + timed_key + ",\"revision\":1}"), "task_id");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (true) {
        std::string status;
        {
            std::lock_guard<std::mutex> lock(scheduler.mutex);
            status = scheduler.runtimes.at(timed_id);
        }
        if (status == "stopping") break;
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    TaskRecord active_timeout;
    assert(plugin.GetTask(timed_id, &active_timeout) == 0 && active_timeout.status == TaskStatus::kRunning);
    scheduler.Finish(timed_id, "stopped");
    await_status(timed_id, TaskStatus::kTimeout);
    // The store, not the browser, drives restart. The original identity must be proven absent first.
    auto automatic = Call(
        plugin, "create",
        R"({"name":"重启采集","sql_text":"SELECT * FROM capture.continuous","auto_start":true,"max_retries":2,"retry_interval_s":3})");
    assert(automatic["auto_start"].GetBool() && Get(automatic, "desired_state") == "stopped");
    const auto auto_key = "\"job_id\":\"" + Get(automatic, "job_id") + "\"";
    const auto auto_start = "{" + auto_key + ",\"revision\":1}";
    auto without = scheduler.dispatched.load();
    assert(plugin.Stop() == 0 && plugin.Start() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    assert(scheduler.dispatched == without);
    const auto old = Get(Call(plugin, "start", auto_start), "task_id");
    assert(plugin.Stop() == 0);
    scheduler.runtimes.erase(old);
    scheduler.query_unavailable = true;
    assert(plugin.Start() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    assert(scheduler.dispatched == without + 1);
    scheduler.query_unavailable = false;
    await_status(old, TaskStatus::kFailed);
    for (int i = 0; i < 100 && scheduler.dispatched == without + 1; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assert(scheduler.dispatched == without + 2);
    auto resumed = Call(plugin, "runs", "{" + auto_key + "}");
    const auto& recent = resumed["items"][0];
    assert(Get(recent, "trigger") == "service_restart" && Get(recent, "previous_task_id") == old);
    const auto replacement = Get(recent, "task_id");
    assert(replacement != old && resumed["items"].Size() == 2);
    Call(plugin, "stop", "{" + auto_key + ",\"task_id\":\"" + old + "\"}", error::CONFLICT);
    auto stopped = Call(plugin, "stop", "{" + auto_key + ",\"task_id\":\"" + replacement + "\"}");
    assert(Get(stopped, "desired_state") == "stopped");
    assert(plugin.Stop() == 0);
    scheduler.runtimes.erase(replacement);
    assert(plugin.Start() == 0);
    await_status(replacement, TaskStatus::kFailed);
    assert(scheduler.dispatched == without + 2);
    Call(plugin, "start", auto_start, error::CONFLICT);
    Call(plugin, "start", "{" + auto_key + ",\"revision\":1,\"acknowledged_task_id\":\"" + old + "\"}",
         error::CONFLICT);
    auto verified =
        Call(plugin, "start", "{" + auto_key + ",\"revision\":1,\"acknowledged_task_id\":\"" + replacement + "\"}");
    const auto verified_id = Get(verified, "task_id");
    scheduler.Finish(verified_id, "completed");
    await_status(verified_id, TaskStatus::kCompleted);
    assert(plugin.Stop() == 0 && plugin.Start() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    assert(scheduler.dispatched == without + 3);
    auto wait_state = [&](const std::string& key, const std::string& expected) {
        for (int n = 0; n < 300; ++n) {
            auto view = Call(plugin, "detail", "{" + key + "}");
            if (Get(view, "state") == expected) return view;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::cerr << Encode(Call(plugin, "detail", "{" + key + "}")) << std::endl;
        std::abort();
    };
    auto fail = [&](const std::string& id, const char* output = "none") {
        assert(plugin.RecordEvidence(
                   id, std::string(R"({"failure":"source_unavailable","input":"not_started","output":")") + output +
                           "\"}") == 0);
        scheduler.Finish(id, "temporary");
    };
    auto begin = Get(Call(plugin, "start", auto_start), "task_id");
    auto baseline = scheduler.dispatched.load();
    fail(begin);
    auto pending = wait_state(auto_key, "waiting_retry");
    assert(pending["recovery"]["next_retry_at"] == 1003 && pending["recovery"]["retries"] == 0 &&
           pending["can_stop"].GetBool());
    Call(plugin, "start", auto_start, error::CONFLICT);
    Call(plugin, "delete", auto_start, error::CONFLICT);
    Call(plugin, "update",
         "{" + auto_key + R"(,"revision":1,"name":"busy","sql_text":"SELECT * FROM capture.continuous"})",
         error::CONFLICT);
    assert(!plugin.Stop() && !plugin.Start());
    clock = 1002;
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    assert(scheduler.dispatched == baseline &&
           wait_state(auto_key, "waiting_retry")["recovery"]["next_retry_at"] == 1003);
    for (int i = 1; i <= 2; ++i) {
        clock = 1000 + 3 * i;
        auto active = wait_state(auto_key, "running");
        assert(Get(active["recovery"], "trigger") == "retry" && active["recovery"]["retries"] == i);
        assert(scheduler.dispatched == baseline + i);
        auto id = Get(active, "active_task_id");
        Call(plugin, "stop", "{" + auto_key + ",\"task_id\":\"" + begin + "\"}", error::CONFLICT);
        fail(id);
        begin = id;
        if (i == 1) wait_state(auto_key, "waiting_retry");
    }
    auto done = wait_state(auto_key, "stopped");
    assert(Get(done["recovery"], "reason").find("耗尽") != std::string::npos && done["recovery"]["retries"] == 2);
    assert(!plugin.Stop() && !plugin.Start());
    clock += 30;
    auto fresh = Call(plugin, "start", auto_start);
    assert(fresh["recovery"]["retries"] == 0 && scheduler.dispatched == baseline + 3);
    begin = Get(fresh, "task_id");
    fail(begin);
    wait_state(auto_key, "waiting_retry");
    scheduler.validation_entered = false;
    scheduler.release_validation = false;
    scheduler.block_next_validation = true;
    clock += 3;
    for (int i = 0; i < 200 && !scheduler.validation_entered; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    assert(scheduler.validation_entered);
    auto revoked = Call(plugin, "stop", "{" + auto_key + ",\"task_id\":\"" + begin + "\"}");
    scheduler.release_validation = true;
    assert(Get(revoked, "desired_state") == "stopped" && revoked["recovery"]["next_retry_at"].IsNull());
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    assert(scheduler.dispatched == baseline + 3);
    for (int limit : {0, 1, 2, 3}) {
        auto def = Call(plugin, "create",
                        std::string(R"({"sql_text":"SELECT * FROM capture.continuous","name":"retry case )") +
                            std::to_string(limit) +
                            "\",\"retry_interval_s\":3,\"max_retries\":" + std::to_string(limit) + "}");
        const auto key = "\"job_id\":\"" + Get(def, "job_id") + "\"";
        auto id = Get(Call(plugin, "start", "{" + key + ",\"revision\":1}"), "task_id");
        if (limit == 3)
            scheduler.Finish(id, "failed");
        else
            fail(id, limit == 2 ? "unknown" : "none");
        if (limit == 1) {
            wait_state(key, "waiting_retry");
            assert(!plugin.Stop() && !plugin.Start());
        }
        auto decision = wait_state(key, limit < 2 ? "stopped" : "review_required");
        assert(Get(decision, "desired_state") == "stopped" && decision["recovery"]["retries"] == 0);
        clock += 20;
    }
    assert(scheduler.dispatched == baseline + 7);
    // A different process observes the original database and dispatches only the live intention.
    const auto cross_process = Get(Call(plugin, "start", auto_start), "task_id");
    assert(plugin.Stop() == 0);
    const auto child = fork();
    assert(child >= 0);
    if (!child) {
        Querier fresh;
        task::TaskPlugin service;
        assert(service.Option(("db_path=" + db).c_str()) == 0 && service.Load(&fresh) == 0 && service.Start() == 0);
        for (int i = 0; i < 100 && fresh.scheduler.dispatched == 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        assert(fresh.scheduler.dispatched == 1);
        auto runs = Call(service, "runs", "{" + auto_key + "}");
        assert(Get(runs["items"][0], "previous_task_id") == cross_process);
        assert(service.Stop() == 0);
        _exit(0);
    }
    int status = 0;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
