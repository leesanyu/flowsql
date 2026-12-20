// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "task_plugin.h"
#include "task_store_sqlite.h"

#include <framework/core/sql_text_splitter.h>
#include <algorithm>
#include <cctype>
#include <common/channel_dataset.hpp>
#include <set>

namespace flowsql::task {
namespace {
using namespace dataset;
std::string Trim(const std::string& text) {
    const auto first = std::find_if_not(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c); });
    const auto last =
        std::find_if_not(text.rbegin(), text.rend(), [](unsigned char c) { return std::isspace(c); }).base();
    return first < last ? std::string(first, last) : "";
}
Json Definition(const TaskStoreSqlite::JobDefinition& job) {
    Json result(rapidjson::kObjectType);
    auto& a = result.GetAllocator();
    Set(result, "job_id", job.job_id, a);
    result.AddMember("revision", job.revision, a);
    Set(result, "name", job.name, a);
    Set(result, "sql_text", job.sql_text, a);
    result.AddMember("timeout_s", job.timeout_s, a);
    result.AddMember("auto_start", job.policy.auto_start, a)
        .AddMember("max_retries", job.policy.max_retries, a)
        .AddMember("retry_interval_s", job.policy.retry_interval_s, a);
    Set(result, "created_at", job.created_at, a);
    Set(result, "updated_at", job.updated_at, a);
    Set(result, "active_task_id", job.active_task_id.empty() ? Value() : Value(job.active_task_id.c_str(), a), a);
    Set(result, "last_task_id", job.last_task_id.empty() ? Value() : Value(job.last_task_id.c_str(), a), a);
    return result;
}
bool Keys(const Value& request, const std::set<std::string>& allowed) {
    std::set<std::string> seen;
    for (const auto& m : request.GetObject())
        if (!allowed.count(Text(m.name)) || !seen.insert(Text(m.name)).second) return false;
    return true;
}
}  // namespace

int TaskPlugin::JobFailure(int rc, const std::string& message, std::string* response) {
    Json body(rapidjson::kObjectType);
    Value issue(rapidjson::kObjectType);
    const std::string code = rc == error::CONFLICT      ? "JOB_CONFLICT"
                             : rc == error::NOT_FOUND   ? "JOB_NOT_FOUND"
                             : rc == error::BAD_REQUEST ? "JOB_INVALID"
                                                        : "JOB_STORAGE_UNAVAILABLE";
    Set(issue, "code", code, body.GetAllocator());
    Set(issue, "message", message, body.GetAllocator());
    body.AddMember("error", issue, body.GetAllocator());
    *response = Encode(body);
    return rc;
}

int32_t TaskPlugin::ValidateJobSql(const std::string& sql, std::string* classification,
                                   const TaskStoreSqlite::JobRun* previous) {
    const auto command = ParseSqlCommand(sql);
    if (!command.error.message.empty() || command.kind != SqlCommandKind::kExecute || command.statements.size() != 1)
        return JobFailure(error::BAD_REQUEST, "长期任务只支持单条持续运行的 SELECT 语句", classification);
    Json request(rapidjson::kObjectType);
    Set(request, "sql", command.statements.front(), request.GetAllocator());
    request.AddMember("require_continuous", true, request.GetAllocator());
    if (previous) {
        auto& a = request.GetAllocator();
        Value prior(rapidjson::kObjectType);
        Json evidence, bindings;
        evidence.Parse(previous->evidence.c_str());
        bindings.Parse(previous->bindings_json.c_str());
        Set(prior, "task_id", previous->task_id, a);
        Set(prior, "job_id", previous->definition.job_id, a);
        prior.AddMember("revision", previous->definition.revision, a);
        prior.AddMember("bindings", Copy(bindings, a), a).AddMember("evidence", Copy(evidence, a), a);
        request.AddMember("previous_run", prior, a);
    }
    int rc = scheduler_client_.ClassifySql(Encode(request), classification);
    if (rc != error::OK) {
        Json issue;
        issue.Parse(classification->c_str());
        std::string reason = "执行服务校验失败";
        if (issue.IsObject() && issue.HasMember("error")) {
            if (issue["error"].IsString())
                reason = Text(issue["error"]);
            else if (issue["error"].IsObject())
                reason = Get(issue["error"], "message", reason);
        }
        return JobFailure(rc, reason, classification);
    }
    Json result;
    result.Parse(classification->c_str());
    if (!result.IsObject() || !result.HasMember("continuous") || !result["continuous"].IsBool() ||
        !result.HasMember("bindings") || !result["bindings"].IsObject() ||
        (Get(result, "task_kind") != "batch" && Get(result, "task_kind") != "stream"))
        return JobFailure(error::INTERNAL_ERROR, "执行服务返回了无效的长期任务分类", classification);
    if (!result["continuous"].GetBool())
        return JobFailure(error::BAD_REQUEST, "有限查询不能保存为长期任务", classification);
    return error::OK;
}

int TaskPlugin::JobView(TaskStoreSqlite::JobDefinition job, std::string* response) {
    if (!job.active_task_id.empty()) {
        TaskStoreSqlite::JobRun run;
        if (store_->GetJobRun(job.active_task_id, &run) != 0) return error::INTERNAL_ERROR;
        (void)SyncJobRun(run);
        if (store_->GetJob(job.job_id, &job) != 0) return error::INTERNAL_ERROR;
    }
    using namespace dataset;
    auto result = Definition(job);
    auto& a = result.GetAllocator();
    const auto& d = job.decision;
    Set(result, "desired_state", job.desired_state, a);
    Value decision(rapidjson::kObjectType);
    Set(decision, "job_id", job.job_id, a);
    Set(decision, "task_id", d.task_id, a);
    Set(decision, "state", d.state, a);
    Set(decision, "trigger", d.trigger, a);
    Set(decision, "reason", d.reason, a);
    Set(decision, "last_error", d.last_error, a);
    Json evidence;
    evidence.Parse(d.evidence.c_str());
    decision.AddMember("revision", job.revision, a)
        .AddMember("retries", d.retries, a)
        .AddMember("next_retry_at", d.next_retry_at ? Value(d.next_retry_at) : Value(), a)
        .AddMember("needs_ack", d.needs_ack, a)
        .AddMember("evidence", Copy(evidence, a), a);
    result.AddMember("recovery", decision, a);
    std::string state = job.has_runs ? "history_cleared" : "never_started";
    std::string basis = "definition";
    const auto& task_id = job.active_task_id.empty() ? job.last_task_id : job.active_task_id;
    TaskRecord record;
    if (!task_id.empty() && GetTask(task_id, &record) == 0) {
        TaskStoreSqlite::JobRun run;
        if (store_->GetJobRun(task_id, &run) != 0) return error::INTERNAL_ERROR;
        state = record.error_code == "PROCESS_RESTART" ? "interrupted" : StatusName(record.status);
        basis = "task_record";
        if (!IsTerminal(record.status)) {
            if (run.dispatch_state != "accepted") {
                state = run.dispatch_state == "submitting" ? "pending" : "reconciliation_pending";
                basis = run.dispatch_state;
            } else if (!run.control_requested.empty()) {
                state = run.control_requested == "cancel" ? "cancelling" : "stopping";
            }
        }
        Value latest(rapidjson::kObjectType);
        Set(latest, "task_id", record.task_id, a);
        Set(latest, "status", StatusName(record.status), a);
        Set(latest, "created_at", record.created_at, a);
        Set(latest, "finished_at", record.finished_at, a);
        Set(latest, "error_code", record.error_code, a);
        Set(latest, "error_message", record.error_message, a);
        result.AddMember("last_run", latest, a);
        result.AddMember("can_cancel",
                         !job.active_task_id.empty() && record.task_kind == "batch" && run.dispatch_state == "accepted",
                         a);
        result.AddMember("can_stop", !job.active_task_id.empty() && run.dispatch_state == "accepted", a);
    } else {
        result.AddMember("last_run", Value(), a);
        result.AddMember("can_cancel", false, a);
        result.AddMember("can_stop", false, a);
    }
    if (d.state == "waiting_retry" || d.state == "review_required" || d.state == "evaluating") {
        state = d.state;
        basis = "recovery";
        result["can_stop"].SetBool(d.state != "review_required");
    } else if (d.state == "stopped" && state == "failed") {
        state = "stopped";
        basis = "recovery";
    }
    const bool idle = job.active_task_id.empty() && job.desired_state == "stopped";
    Set(result, "state", state, a);
    Set(result, "state_basis", basis, a);
    result.AddMember("can_start", idle, a);
    result.AddMember("can_edit", idle, a);
    result.AddMember("can_delete", idle, a);
    *response = Encode(result);
    return error::OK;
}

int32_t TaskPlugin::HandleJobs(const std::string& operation, const std::string& text, std::string& response) {
    using namespace dataset;
    Json request;
    if (text.size() > 128 * 1024 || !JsonNestingWithin(text, 8) || request.Parse(text.c_str()).HasParseError() ||
        !request.IsObject())
        return JobFailure(error::BAD_REQUEST, "请求必须是有效的 JSON 对象", &response);
    const bool definition = operation == "create" || operation == "update";
    std::set<std::string> allowed;
    if (definition) allowed = {"name", "sql_text", "timeout_s", "auto_start", "max_retries", "retry_interval_s"};
    if (operation == "start") allowed.insert("acknowledged_task_id");
    if (operation != "create" && operation != "list") allowed.insert("job_id");
    if (operation == "update" || operation == "delete" || operation == "start") allowed.insert("revision");
    if (operation == "stop" || operation == "cancel") allowed.insert("task_id");
    if (operation == "list" || operation == "runs") {
        allowed.insert("page");
        allowed.insert("page_size");
    }
    if (operation == "list") allowed.insert("search");
    if (!Keys(request, allowed)) return JobFailure(error::BAD_REQUEST, "请求字段无效或重复", &response);
    auto job_id = Get(request, "job_id");
    if (operation != "create" && operation != "list" && (job_id.empty() || job_id.find('\0') != std::string::npos))
        return JobFailure(error::BAD_REQUEST, "必须指定长期任务", &response);
    if ((operation == "update" || operation == "delete" || operation == "start") &&
        (!request.HasMember("revision") || !request["revision"].IsInt64() || request["revision"].GetInt64() < 1))
        return JobFailure(error::BAD_REQUEST, "必须指定有效修订", &response);
    int page = 1, size = 20;
    for (const auto& entry : {std::make_pair("page", &page), std::make_pair("page_size", &size)}) {
        if (request.HasMember(entry.first)) {
            if (!request[entry.first].IsInt() || request[entry.first].GetInt() < 1)
                return JobFailure(error::BAD_REQUEST, "分页参数无效", &response);
            *entry.second = request[entry.first].GetInt();
        }
    }
    if (size > 100 || (request.HasMember("search") && !request["search"].IsString()))
        return JobFailure(error::BAD_REQUEST, "分页或搜索参数无效", &response);
    if (EnsureDb() != 0) return JobFailure(error::INTERNAL_ERROR, "任务存储不可用", &response);
    int rc = error::OK;
    if (operation == "stop" || operation == "cancel") {
        const auto task_id = Get(request, "task_id");
        if (task_id.empty() || task_id.find('\0') != std::string::npos)
            return JobFailure(error::BAD_REQUEST, "必须指定运行身份", &response);
        return ControlJob(job_id, task_id, operation == "cancel", &response);
    }
    if (operation == "start") {
        TaskStoreSqlite::JobDefinition job;
        rc = store_->GetJob(job_id, &job);
        TaskStoreSqlite::JobLaunch launch;
        if (request.HasMember("acknowledged_task_id")) {
            launch.acknowledged_task_id = Get(request, "acknowledged_task_id");
            if (launch.acknowledged_task_id.empty() || launch.acknowledged_task_id.find('\0') != std::string::npos)
                return JobFailure(error::BAD_REQUEST, "必须确认有效的上次运行身份", &response);
        }
        if (rc == 0) return StartJob(job, request["revision"].GetInt64(), launch, &response);
        return JobFailure(rc, "长期任务不存在", &response);
    }
    if (definition) {
        TaskStoreSqlite::JobDefinition job;
        job.job_id = operation == "create" ? "job_" + Token() : job_id;
        job.name = Trim(Get(request, "name"));
        job.sql_text = Get(request, "sql_text");
        if (job.name.empty() || job.name.find('\0') != std::string::npos || job.sql_text.empty() ||
            job.sql_text.find('\0') != std::string::npos || job.sql_text.size() > 64 * 1024 ||
            (request.HasMember("timeout_s") && (!request["timeout_s"].IsInt() || request["timeout_s"].GetInt() < 0)))
            return JobFailure(error::BAD_REQUEST, "名称、SQL 或超时参数无效", &response);
        if (request.HasMember("timeout_s")) job.timeout_s = request["timeout_s"].GetInt();
        if (request.HasMember("auto_start")) {
            if (!request["auto_start"].IsBool())
                return JobFailure(error::BAD_REQUEST, "自启开关必须为布尔值", &response);
            job.policy.auto_start = request["auto_start"].GetBool();
        }
        for (const auto& field : {std::make_pair("max_retries", &job.policy.max_retries),
                                  std::make_pair("retry_interval_s", &job.policy.retry_interval_s)}) {
            if (!request.HasMember(field.first)) continue;
            const auto& value = request[field.first];
            if (!value.IsInt() || value.GetInt() < 0)
                return JobFailure(error::BAD_REQUEST, "重试次数和间隔必须为非负整数", &response);
            *field.second = value.GetInt();
        }
        if (job.policy.max_retries && !job.policy.retry_interval_s)
            return JobFailure(error::BAD_REQUEST, "启用重试时必须设置正整数秒间隔", &response);
        if (operation == "update") job.revision = request["revision"].GetInt64();
        std::string classification;
        rc = ValidateJobSql(job.sql_text, &classification);
        if (rc != 0) {
            response = classification;
            return rc;
        }
        rc = operation == "create" ? store_->CreateJob(&job) : store_->UpdateJob(&job);
        if (rc == 0) {
            rc = JobView(job, &response);
            if (rc == 0) return 0;
        }
    } else if (operation == "list") {
        std::vector<TaskStoreSqlite::JobDefinition> jobs;
        int64_t total = 0;
        rc = store_->ListJobs(page, size, Get(request, "search"), &jobs, &total);
        if (rc == 0) {
            Json result(rapidjson::kObjectType);
            auto& a = result.GetAllocator();
            Value items(rapidjson::kArrayType);
            for (const auto& job : jobs) {
                Json view;
                std::string view_text;
                rc = JobView(job, &view_text);
                if (rc != 0) return JobFailure(rc, "读取运行状态失败", &response);
                view.Parse(view_text.c_str());
                view.RemoveMember("sql_text");
                items.PushBack(Copy(view, a), a);
            }
            result.AddMember("items", items, a)
                .AddMember("total", total, a)
                .AddMember("page", page, a)
                .AddMember("page_size", size, a);
            response = Encode(result);
            return 0;
        }
    } else if (operation == "detail") {
        TaskStoreSqlite::JobDefinition job;
        rc = store_->GetJob(job_id, &job);
        if (rc == 0) {
            rc = JobView(job, &response);
            if (rc == 0) return 0;
        }
    } else if (operation == "delete") {
        rc = store_->DeleteJob(job_id, request["revision"].GetInt64());
        if (rc == 0) {
            Json result(rapidjson::kObjectType);
            Set(result, "job_id", job_id, result.GetAllocator());
            response = Encode(result);
            return 0;
        }
    } else if (operation == "runs") {
        std::vector<TaskStoreSqlite::JobRun> runs;
        int64_t total = 0;
        rc = store_->ListJobRuns(job_id, page, size, &runs, &total);
        if (rc == 0) {
            Json result(rapidjson::kObjectType);
            auto& a = result.GetAllocator();
            Value items(rapidjson::kArrayType);
            for (const auto& run : runs) {
                auto snapshot = Definition(run.definition);
                Set(snapshot, "task_id", run.task_id, snapshot.GetAllocator());
                std::string detail;
                const auto detail_rc = HandleDetail("", "{\"task_id\":\"" + run.task_id + "\"}", detail);
                if (detail_rc != 0) return JobFailure(detail_rc, "读取运行记录失败", &response);
                Json record, bindings;
                record.Parse(detail.c_str());
                bindings.Parse(run.bindings_json.c_str());
                snapshot.AddMember("task", Copy(record, snapshot.GetAllocator()), snapshot.GetAllocator());
                snapshot.AddMember("bindings", Copy(bindings, snapshot.GetAllocator()), snapshot.GetAllocator());
                Set(snapshot, "trigger", run.trigger, snapshot.GetAllocator());
                Set(snapshot, "previous_task_id", run.previous_task_id, snapshot.GetAllocator());
                Json evidence;
                evidence.Parse(run.evidence.c_str());
                snapshot.AddMember("evidence", Copy(evidence, snapshot.GetAllocator()), snapshot.GetAllocator());
                Set(snapshot, "dispatch_state", run.dispatch_state, snapshot.GetAllocator());
                Set(snapshot, "control_requested", run.control_requested, snapshot.GetAllocator());
                items.PushBack(Copy(snapshot, a), a);
            }
            result.AddMember("items", items, a)
                .AddMember("total", total, a)
                .AddMember("page", page, a)
                .AddMember("page_size", size, a);
            response = Encode(result);
            return 0;
        }
    }
    return JobFailure(rc,
                      rc == error::CONFLICT    ? "名称、修订或运行状态发生冲突，请刷新后核对"
                      : rc == error::NOT_FOUND ? "长期任务不存在"
                                               : "任务存储操作失败",
                      &response);
}
}  // namespace flowsql::task
