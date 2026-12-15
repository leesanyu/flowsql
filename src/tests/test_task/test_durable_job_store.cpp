// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <common/error_code.h>
#include <services/task/task_store_sqlite.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <thread>

using namespace flowsql;
using flowsql::task::TaskStoreSqlite;

int main() {
    char directory[] = "/tmp/flowsql-durable-store-XXXXXX";
    assert(mkdtemp(directory));
    TaskStoreSqlite store;
    TaskStoreSqlite::OpenOptions options;
    options.db_dir = directory;
    assert(store.Open(options) == 0);
    TaskStoreSqlite::JobDefinition job;
    job.job_id = "job-monitor";
    job.name = "出口流量监控";
    job.sql_text = "SELECT * FROM stream.monitor WITH interval=15";
    assert(store.CreateJob(&job) == error::OK);
    assert(job.revision == 1 && !job.created_at.empty());
    std::vector<TaskRecord> tasks;
    int64_t total = 0;
    assert(store.ListTasks(1, 20, "", "", &tasks, &total) == 0 && total == 0);
    std::vector<TaskStoreSqlite::JobDefinition> definitions;
    assert(store.ListJobs(1, 1, "流量", &definitions, &total) == 0 && total == 1);
    assert(definitions.size() == 1 && definitions[0].job_id == job.job_id);
    assert(store.ListJobs(2, 1, "", &definitions, &total) == 0 && definitions.empty() && total == 1);
    auto duplicate = job;
    duplicate.job_id = "job-other";
    assert(store.CreateJob(&duplicate) == error::CONFLICT);
    assert(store.Close() == 0 && store.Open(options) == 0);
    TaskStoreSqlite::JobDefinition loaded;
    assert(store.GetJob(job.job_id, &loaded) == 0 && loaded.sql_text == job.sql_text);
    auto edited = job;
    edited.sql_text = "SELECT * FROM stream.monitor WITH interval=60";
    assert(loaded.desired_state == "stopped" && !loaded.policy.auto_start && loaded.policy.max_retries == 0);
    edited.policy = {true, 2, 15};
    assert(store.UpdateJob(&edited) == 0 && edited.revision == 2);
    assert(store.UpdateJob(&job) == error::CONFLICT);
    assert(store.DeleteJob(job.job_id, 1) == error::CONFLICT);

    TaskStoreSqlite::TaskCreateParams params;
    params.task_id = "run-1";
    params.sqls_json = "[\"monitor\"]";
    params.task_kind = "batch";
    params.runtime_task_id = params.task_id;
    std::atomic<int> claimed{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 12; ++i)
        threads.emplace_back([&, i] {
            auto request = params;
            request.task_id = "run-" + std::to_string(i);
            int rc = store.ClaimJobRun(edited, request, "{\"source\":\"monitor\"}", {});
            assert(rc == 0 || rc == error::CONFLICT);
            if (rc == 0) ++claimed;
        });
    for (auto& t : threads) t.join();
    assert(claimed == 1);
    assert(store.GetJob(job.job_id, &loaded) == 0 && !loaded.active_task_id.empty());
    assert(loaded.desired_state == "running" && loaded.policy.auto_start && loaded.policy.retry_interval_s == 15);
    const auto first = loaded.active_task_id;
    std::vector<TaskStoreSqlite::JobRun> active;
    assert(store.ListActiveJobRuns(&active) == 0 && active.size() == 1);
    assert(store.UpdateJob(&edited) == error::CONFLICT);
    assert(store.DeleteJob(job.job_id, 2) == error::CONFLICT);
    assert(store.DeleteTask(first) != 0);
    TaskStoreSqlite::JobRun snapshot;
    assert(store.GetJobRun(first, &snapshot) == 0);
    assert(snapshot.definition.revision == 2 && snapshot.definition.sql_text == edited.sql_text);
    assert(snapshot.dispatch_state == "submitting");
    assert(store.SetJobRunDispatch(first, "uncertain") == 0);
    assert(store.SetJobRunControl(first, "stop") == error::CONFLICT);
    assert(store.SetJobRunDispatch(first, "accepted") == 0);
    assert(store.SetJobRunControl(first, "stop") == 0);
    assert(store.Close() == 0 && store.Open(options) == 0);
    assert(store.GetJob(job.job_id, &loaded) == 0 && loaded.active_task_id == first);
    assert(loaded.desired_state == "stopped" && loaded.policy.max_retries == 2);
    assert(store.CleanupOrphans() == 0);
    TaskRecord interrupted;
    assert(store.GetTask(first, &interrupted) == 0 && interrupted.status == TaskStatus::kPending);
    assert(store.GetJobRun(first, &snapshot) == 0 && snapshot.dispatch_state == "restart_pending");
    TaskStoreSqlite::TaskStatusUpdate restart;
    restart.task_id = first;
    restart.new_status = TaskStatus::kFailed;
    restart.error_code = "PROCESS_RESTART";
    assert(store.UpdateStatus(restart) == 0);
    assert(store.GetJob(job.job_id, &loaded) == 0 && loaded.active_task_id.empty());
    assert(store.ListTasks(1, 20, "", "", &tasks, &total) == 0 && total == 1);
    edited.timeout_s = 30;
    assert(store.UpdateJob(&edited) == 0 && edited.revision == 3);
    params.task_id = "second-run";
    assert(store.ClaimJobRun(edited, params, "{}", {}) == 0);
    TaskStoreSqlite::TaskStatusUpdate update;
    update.task_id = params.task_id;
    update.new_status = TaskStatus::kStopped;
    assert(store.UpdateStatus(update) == 0);
    assert(store.GetJobRun(first, &snapshot) == 0 && snapshot.definition.revision == 2);
    std::vector<TaskStoreSqlite::JobRun> runs;
    assert(store.ListJobRuns(job.job_id, 1, 20, &runs, &total) == 0 && total == 2);
    assert(runs.front().task_id == params.task_id && runs.front().definition.timeout_s == 30);
    options.retention_max_count = 1;
    assert(store.Close() == 0 && store.Open(options) == 0);
    assert(store.RunRetentionCleanup() == 0);
    assert(store.GetTask(first, &interrupted) != 0);
    assert(store.GetJob(job.job_id, &loaded) == 0 && loaded.last_task_id == params.task_id);
    assert(store.DeleteTask(params.task_id) == 0);
    assert(store.GetJob(job.job_id, &loaded) == 0 && loaded.has_runs && loaded.last_task_id.empty());
    params.task_id = "third-run";
    assert(store.ClaimJobRun(loaded, params, "{}", {}) == 0);
    assert(store.SetJobRunControl(first, "stop") == error::CONFLICT);
    assert(store.GetJob(job.job_id, &loaded) == 0 && loaded.desired_state == "running");
    update.task_id = params.task_id;
    update.new_status = TaskStatus::kFailed;
    update.error_code = "PROCESS_RESTART";
    assert(store.UpdateStatus(update) == 0);
    assert(store.GetJob(job.job_id, &loaded) == 0 && loaded.decision.state == "evaluating");
    assert(store.DeleteTask(params.task_id) != 0 && store.UpdateJob(&loaded) == error::CONFLICT);
    TaskStoreSqlite::JobLaunch resume;
    resume.trigger = "service_restart";
    params.task_id = "resume";
    assert(store.ClaimJobRun(loaded, params, "{}", resume) == 0);
    assert(store.GetJobRun(params.task_id, &snapshot) == 0 && snapshot.trigger == "service_restart");
    assert(snapshot.previous_task_id == "third-run" && snapshot.definition.policy.max_retries == 2);
    update.task_id = params.task_id;
    update.new_status = TaskStatus::kCompleted;
    update.error_code.clear();
    assert(store.UpdateStatus(update) == 0);
    assert(store.GetJob(job.job_id, &loaded) == 0 && loaded.desired_state == "stopped");
    options.retention_max_count = 1;
    assert(store.Close() == 0 && store.Open(options) == 0);
    assert(store.RunRetentionCleanup() == 0);
    assert(store.GetJob(job.job_id, &loaded) == 0 && loaded.has_runs && loaded.last_task_id == params.task_id);
    assert(store.DeleteJob(job.job_id, 3) == 0);
    assert(store.GetJob(job.job_id, &loaded) == error::NOT_FOUND);
    assert(store.GetTask(params.task_id, &interrupted) == 0);
    assert(store.ListJobRuns(job.job_id, 1, 20, &runs, &total) == 0 && total == 1);
    assert(store.Close() == 0);
}
