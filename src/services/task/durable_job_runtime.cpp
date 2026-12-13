// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <framework/core/sql_parser.h>
#include "task_plugin.h"
#include "task_sql_utils.h"

#include <framework/core/sql_text_splitter.h>
#include <common/channel_dataset.hpp>

namespace flowsql::task {
using namespace dataset;

int TaskPlugin::JobResponse(const std::string& job_id, const std::string& task_id, const std::string& request_status,
                            std::string* response) {
    TaskStoreSqlite::JobDefinition job;
    int rc = store_->GetJob(job_id, &job);
    if (rc == 0) rc = JobView(job, response);
    if (rc != 0) return JobFailure(rc, "读取长期任务失败", response);
    Json body;
    body.Parse(response->c_str());
    Set(body, "task_id", task_id, body.GetAllocator());
    Set(body, "request_status", request_status, body.GetAllocator());
    *response = Encode(body);
    return 0;
}

int TaskPlugin::StartJob(const TaskStoreSqlite::JobDefinition& job, int64_t revision, std::string* response) {
    auto conflict = [&] {
        JobFailure(error::CONFLICT, "修订已变化或已有运行，请刷新后核对", response);
        TaskStoreSqlite::JobDefinition current;
        if (store_->GetJob(job.job_id, &current) == 0) {
            Json body;
            body.Parse(response->c_str());
            Set(body, "active_task_id", current.active_task_id, body.GetAllocator());
            body.AddMember("revision", current.revision, body.GetAllocator());
            *response = Encode(body);
        }
        return error::CONFLICT;
    };
    if (job.revision != revision || !job.active_task_id.empty()) return conflict();
    std::string classification;
    int rc = ValidateJobSql(job.sql_text, &classification);
    if (rc != 0) {
        *response = classification;
        return rc;
    }
    Json policy;
    policy.Parse(classification.c_str());
    const auto kind = Get(policy, "task_kind");
    const auto command = ParseSqlCommand(job.sql_text);
    Json sqls(rapidjson::kArrayType);
    sqls.PushBack(Value(command.statements.front().c_str(), sqls.GetAllocator()), sqls.GetAllocator());
    TaskStoreSqlite::TaskCreateParams params;
    params.task_id = MakeNowTaskId(++seq_);
    params.runtime_task_id = params.task_id;
    params.task_kind = kind;
    params.sqls_json = Encode(sqls);
    // A query cannot declare an absent runtime while its submission is still in flight.
    {
        std::lock_guard<std::mutex> lock(job_dispatch_mu_);
        job_dispatching_.insert(params.task_id);
    }
    const auto dispatch_guard = std::unique_ptr<void, std::function<void(void*)>>(
        reinterpret_cast<void*>(1), [this, id = params.task_id](void*) {
            std::lock_guard<std::mutex> lock(job_dispatch_mu_);
            job_dispatching_.erase(id);
        });
    rc = store_->ClaimJobRun(job.job_id, revision, params, Encode(policy["bindings"]));
    if (rc == error::CONFLICT) return conflict();
    if (rc != 0) return JobFailure(rc, "登记运行失败，未派发", response);
    Json submit(rapidjson::kObjectType);
    auto& a = submit.GetAllocator();
    Set(submit, "runtime_task_id", params.task_id, a);
    submit.AddMember("timeout_s", job.timeout_s, a);
    if (kind == "stream") {
        Set(submit, "execution_kind", "single", a);
        Set(submit, "sql_text", job.sql_text, a);
    } else {
        submit.AddMember("sqls", Copy(sqls, a), a);
    }
    std::string reply;
    rc = kind == "stream" ? scheduler_client_.ExecuteStream(Encode(submit), &reply)
                          : scheduler_client_.SubmitBatch(Encode(submit), &reply);
    Json accepted;
    accepted.Parse(reply.c_str());
    const bool confirmed = rc == 0 && accepted.IsObject() && Get(accepted, "runtime_task_id") == params.task_id;
    const bool rejected = rc == error::BAD_REQUEST || rc == error::NOT_FOUND || rc == error::CONFLICT;
    if (confirmed) {
        if (store_->SetJobRunDispatch(params.task_id, "accepted") != 0)
            return JobFailure(error::INTERNAL_ERROR, "运行已受理，状态持久化失败，请按原身份核对", response);
    } else if (rejected) {
        if (UpdateStatus(params.task_id, TaskStatus::kFailed, "DISPATCH_REJECTED", reply, "dispatch", 0, 0, "") != 0)
            return JobFailure(error::INTERNAL_ERROR, "拒绝结果持久化失败，请按原身份核对", response);
    } else if (store_->SetJobRunDispatch(params.task_id, "uncertain") != 0) {
        return JobFailure(error::INTERNAL_ERROR, "提交结果未知，请按原身份核对", response);
    }
    const int view_rc = JobResponse(job.job_id, params.task_id,
                                    confirmed  ? "accepted"
                                    : rejected ? "rejected"
                                               : "reconciliation_pending",
                                    response);
    if (view_rc != 0) return view_rc;
    if (!confirmed) {
        Json body, issue(rapidjson::kObjectType);
        body.Parse(response->c_str());
        Set(issue, "code", rejected ? "JOB_DISPATCH_REJECTED" : "JOB_RECONCILING", body.GetAllocator());
        Set(issue, "message",
            rejected ? "执行服务拒绝启动，请查看运行详情" : "提交结果尚未确认，已保留运行身份；核对完成前不能重复启动",
            body.GetAllocator());
        body.AddMember("error", Copy(issue, body.GetAllocator()), body.GetAllocator());
        *response = Encode(body);
    }
    return confirmed ? 0 : rejected ? rc : error::UNAVAILABLE;
}

int TaskPlugin::SyncJobRun(const TaskStoreSqlite::JobRun& run) {
    {
        std::lock_guard<std::mutex> lock(job_dispatch_mu_);
        if (job_dispatching_.count(run.task_id)) return 0;
    }
    TaskRecord record;
    if (GetTask(run.task_id, &record) != 0) return error::NOT_FOUND;
    if (IsTerminal(record.status)) return 0;
    int rc;
    if (record.task_kind == "batch") {
        rc = SyncBatchRuntimeTask(&record);
    } else {
        Json request(rapidjson::kObjectType), status;
        Set(request, "task_id", record.runtime_task_id, request.GetAllocator());
        std::string reply;
        rc = scheduler_client_.QueryStreamStatus(Encode(request), &reply);
        if (rc == 0) {
            status.Parse(reply.c_str());
            if (!status.IsObject() || !status.HasMember("status") || !status["status"].IsString())
                return error::INTERNAL_ERROR;
            const auto mapped = MapStreamRuntimeStatus(Get(status, "status"));
            const int64_t rows = status.HasMember("output_rows") && status["output_rows"].IsInt64()
                                     ? status["output_rows"].GetInt64()
                                     : record.result_row_count;
            std::string code;
            int number = 0;
            if (status.HasMember("error_code")) ParseRuntimeErrorCode(status["error_code"], &code, &number);
            const bool timed_out = run.control_requested == "timeout" && IsTerminal(mapped);
            rc = UpdateStatus(run.task_id, timed_out ? TaskStatus::kTimeout : mapped, timed_out ? "TIMEOUT" : code,
                              Get(status, "error_message"), "stream_status", rows, 0,
                              SqlParser().Parse(ParseSqlCommand(run.definition.sql_text).statements.front()).dest);
        }
    }
    if (rc == error::NOT_FOUND) {
        return UpdateStatus(run.task_id, TaskStatus::kFailed,
                            run.dispatch_state == "restart_pending" ? "PROCESS_RESTART" : "DISPATCH_NOT_FOUND",
                            "已核实原运行身份不存在，未自动重发", "reconcile", 0, 0, "");
    }
    if (rc != 0) {
        const int saved = store_->SetJobRunDispatch(
            run.task_id, run.dispatch_state == "restart_pending" ? "restart_pending" : "uncertain");
        return saved == 0 ? rc : saved;
    }
    return store_->SetJobRunDispatch(run.task_id, "accepted");
}

int TaskPlugin::ControlJob(const std::string& job_id, const std::string& task_id, bool cancel, std::string* response) {
    TaskStoreSqlite::JobDefinition job;
    int rc = store_->GetJob(job_id, &job);
    if (rc != 0) return JobFailure(rc, "长期任务不存在", response);
    if (job.active_task_id != task_id)
        return JobFailure(error::CONFLICT, "指定运行已结束或已被替换，请刷新后核对", response);
    TaskStoreSqlite::JobRun run;
    TaskRecord record;
    if (store_->GetJobRun(task_id, &run) != 0 || GetTask(task_id, &record) != 0)
        return JobFailure(error::INTERNAL_ERROR, "读取运行失败", response);
    cancel = cancel || run.control_requested == "cancel";
    if (record.task_kind == "stream" && cancel)
        return JobFailure(error::BAD_REQUEST, "单条 Stream 当前只支持正常停止，不支持强制取消", response);
    if (run.dispatch_state != "accepted")
        return JobFailure(error::CONFLICT, "运行尚待核对，请等待原身份确认", response);
    if (store_->SetJobRunControl(task_id, cancel ? "cancel" : "stop") != 0)
        return JobFailure(error::INTERNAL_ERROR, "登记停止请求失败，未发送", response);
    Json request(rapidjson::kObjectType);
    auto& a = request.GetAllocator();
    Set(request, record.task_kind == "batch" ? "runtime_task_id" : "task_id", record.runtime_task_id, a);
    if (record.task_kind == "batch") Set(request, "mode", cancel ? "cancel" : "stop", a);
    std::string reply;
    rc = record.task_kind == "batch" ? scheduler_client_.StopBatch(Encode(request), &reply)
                                     : scheduler_client_.StopStream(Encode(request), &reply);
    if (rc != 0) {
        if (store_->SetJobRunDispatch(task_id, "uncertain") != 0)
            return JobFailure(error::INTERNAL_ERROR, "停止结果状态保存失败", response);
        return JobFailure(rc, "停止结果尚未确认，请核对原运行状态", response);
    }
    // Request acceptance does not release the active slot. Only runtime terminal status does.
    (void)SyncJobRun(run);
    return JobResponse(job_id, task_id, "accepted", response);
}
}  // namespace flowsql::task
