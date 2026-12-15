// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "task_store_sqlite.h"

#include <common/error_code.h>
#include <sqlite3.h>

#include <memory>

namespace flowsql::task {
namespace {
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
Statement Prepare(sqlite3* db, const std::string& sql) {
    sqlite3_stmt* statement = nullptr;
    sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr);
    return Statement(statement, sqlite3_finalize);
}
void Bind(sqlite3_stmt* statement, int index, const std::string& value) {
    sqlite3_bind_text(statement, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
}
std::string Text(sqlite3_stmt* statement, int column) {
    const auto* value = sqlite3_column_text(statement, column);
    return value ? std::string(reinterpret_cast<const char*>(value), sqlite3_column_bytes(statement, column)) : "";
}
struct Transaction {
    sqlite3* db;
    bool committed = false;
    ~Transaction() {
        if (!committed) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    int Commit() {
        committed = sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK;
        return committed ? error::OK : error::INTERNAL_ERROR;
    }
};
const char* kJobColumns =
    "j.job_id,j.revision,j.name,j.sql_text,j.timeout_s,j.created_at,j.updated_at,"
    "COALESCE((SELECT r.task_id FROM durable_job_runs r JOIN tasks t ON t.task_id=r.task_id "
    "WHERE r.job_id=j.job_id AND t.status IN ('pending','running') LIMIT 1),''),"
    "COALESCE((SELECT r.task_id FROM durable_job_runs r WHERE r.job_id=j.job_id ORDER BY r.rowid DESC LIMIT "
    "1),''),j.has_runs,j.auto_start,j.max_retries,j.retry_interval_s,j.desired_state,j.anchor_id,"
    "j.recovery_state,j.trigger_kind,j.reason,j.last_error,j.retries,j.next_retry_at,j.evidence,j.needs_ack";
void BindPolicy(sqlite3_stmt* s, int index, const TaskStoreSqlite::JobPolicy& policy) {
    sqlite3_bind_int(s, index, policy.auto_start);
    sqlite3_bind_int(s, index + 1, policy.max_retries);
    sqlite3_bind_int(s, index + 2, policy.retry_interval_s);
}
TaskStoreSqlite::JobPolicy ReadPolicy(sqlite3_stmt* s, int index) {
    return {sqlite3_column_int(s, index) != 0, sqlite3_column_int(s, index + 1), sqlite3_column_int(s, index + 2)};
}
TaskStoreSqlite::JobDefinition ReadJob(sqlite3_stmt* s) {
    TaskStoreSqlite::JobDefinition job;
    job.job_id = Text(s, 0);
    job.revision = sqlite3_column_int64(s, 1);
    job.name = Text(s, 2);
    job.sql_text = Text(s, 3);
    job.timeout_s = sqlite3_column_int(s, 4);
    job.created_at = Text(s, 5);
    job.updated_at = Text(s, 6);
    job.active_task_id = Text(s, 7);
    job.last_task_id = Text(s, 8);
    job.has_runs = sqlite3_column_int(s, 9) != 0;
    job.policy = ReadPolicy(s, 10);
    job.desired_state = Text(s, 13);
    job.decision = {Text(s, 14),
                    Text(s, 15),
                    Text(s, 16),
                    Text(s, 17),
                    Text(s, 18),
                    sqlite3_column_int(s, 19),
                    sqlite3_column_int64(s, 20),
                    Text(s, 21),
                    sqlite3_column_int(s, 22) != 0};
    return job;
}
const char* kRunColumns =
    "r.job_id,r.revision,r.name,r.sql_text,r.timeout_s,r.task_id,r.bindings_json,r.dispatch_state,r.control_requested,"
    "r.auto_start,r.max_retries,r.retry_interval_s,r.trigger_kind,r.previous_task_id,r.evidence";
TaskStoreSqlite::JobRun ReadRun(sqlite3_stmt* s) {
    TaskStoreSqlite::JobRun run;
    run.definition.job_id = Text(s, 0);
    run.definition.revision = sqlite3_column_int64(s, 1);
    run.definition.name = Text(s, 2);
    run.definition.sql_text = Text(s, 3);
    run.definition.timeout_s = sqlite3_column_int(s, 4);
    run.task_id = Text(s, 5);
    run.bindings_json = Text(s, 6);
    run.dispatch_state = Text(s, 7);
    run.control_requested = Text(s, 8);
    run.definition.policy = ReadPolicy(s, 9);
    run.trigger = Text(s, 12);
    run.previous_task_id = Text(s, 13);
    run.evidence = Text(s, 14);
    return run;
}
}  // namespace

int TaskStoreSqlite::EnsureJobSchemaNoLock() {
    const char* sql = R"sql(
        CREATE TABLE IF NOT EXISTS durable_jobs(
            job_id TEXT PRIMARY KEY, revision INTEGER NOT NULL, name TEXT NOT NULL UNIQUE,
            sql_text TEXT NOT NULL, timeout_s INTEGER NOT NULL,
            created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP, updated_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
            has_runs INTEGER NOT NULL DEFAULT 0, auto_start INTEGER NOT NULL, max_retries INTEGER NOT NULL,
            retry_interval_s INTEGER NOT NULL, desired_state TEXT NOT NULL DEFAULT 'stopped',
            anchor_id TEXT NOT NULL DEFAULT '', recovery_state TEXT NOT NULL DEFAULT 'idle',
            trigger_kind TEXT NOT NULL DEFAULT '', reason TEXT NOT NULL DEFAULT '', last_error TEXT NOT NULL DEFAULT '',
            retries INTEGER NOT NULL DEFAULT 0, next_retry_at INTEGER NOT NULL DEFAULT 0,
            evidence TEXT NOT NULL DEFAULT '{}', needs_ack INTEGER NOT NULL DEFAULT 0);
        CREATE INDEX IF NOT EXISTS durable_job_anchor ON durable_jobs(anchor_id);
        CREATE TABLE IF NOT EXISTS durable_job_runs(
            task_id TEXT PRIMARY KEY REFERENCES tasks(task_id) ON DELETE CASCADE, job_id TEXT NOT NULL,
            revision INTEGER NOT NULL, name TEXT NOT NULL, sql_text TEXT NOT NULL, timeout_s INTEGER NOT NULL,
            bindings_json TEXT NOT NULL, dispatch_state TEXT NOT NULL DEFAULT 'submitting',
            control_requested TEXT NOT NULL DEFAULT '', auto_start INTEGER NOT NULL, max_retries INTEGER NOT NULL,
            retry_interval_s INTEGER NOT NULL, trigger_kind TEXT NOT NULL, previous_task_id TEXT NOT NULL,
            evidence TEXT NOT NULL);
        CREATE INDEX IF NOT EXISTS durable_job_runs_job ON durable_job_runs(job_id);
        CREATE TRIGGER IF NOT EXISTS durable_job_terminal AFTER UPDATE OF status ON tasks
        WHEN NEW.status NOT IN ('running','pending') BEGIN
            UPDATE durable_jobs SET
                desired_state=CASE WHEN NEW.status='failed' AND desired_state='running'
                    AND (NEW.error_code!='PROCESS_RESTART' OR auto_start) THEN 'running' ELSE 'stopped' END,
                recovery_state=CASE WHEN NEW.status='failed' AND desired_state='running'
                    AND (NEW.error_code!='PROCESS_RESTART' OR auto_start) THEN 'evaluating' ELSE 'stopped' END,
                reason=CASE WHEN desired_state='stopped' THEN reason
                    WHEN NEW.error_code='PROCESS_RESTART' AND NOT auto_start THEN '未开启重启自启'
                    WHEN NEW.status='failed' THEN NEW.error_code ELSE NEW.status END,
                needs_ack=(NEW.error_code='PROCESS_RESTART' OR NEW.status='cancelled'),
                last_error=NEW.error_message
            WHERE anchor_id=NEW.task_id;
        END;
        CREATE TRIGGER IF NOT EXISTS durable_job_control AFTER UPDATE OF control_requested ON durable_job_runs BEGIN
            UPDATE durable_jobs SET desired_state='stopped', recovery_state='stopped', reason=NEW.control_requested,
                next_retry_at=0 WHERE anchor_id=NEW.task_id;
        END;
        CREATE TRIGGER IF NOT EXISTS durable_job_evidence AFTER UPDATE OF evidence ON durable_job_runs BEGIN
            UPDATE durable_jobs SET evidence=NEW.evidence WHERE anchor_id=NEW.task_id;
        END;
    )sql";
    return sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) == SQLITE_OK ? 0 : -1;
}

int TaskStoreSqlite::GetJobNoLock(const std::string& id, JobDefinition* job) {
    auto s = Prepare(db_, std::string("SELECT ") + kJobColumns + " FROM durable_jobs j WHERE j.job_id=?1");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, id);
    const int rc = sqlite3_step(s.get());
    if (rc != SQLITE_ROW) return rc == SQLITE_DONE ? error::NOT_FOUND : error::INTERNAL_ERROR;
    *job = ReadJob(s.get());
    return error::OK;
}
int TaskStoreSqlite::GetJob(const std::string& id, JobDefinition* job) {
    std::lock_guard<std::mutex> lock(db_mu_);
    return GetJobNoLock(id, job);
}
int TaskStoreSqlite::CreateJob(JobDefinition* job) {
    std::lock_guard<std::mutex> lock(db_mu_);
    auto s = Prepare(
        db_,
        "INSERT INTO durable_jobs(job_id,revision,name,sql_text,timeout_s,auto_start,max_retries,retry_interval_s) "
        "VALUES(?1,1,?2,?3,?4,?5,?6,?7)");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, job->job_id);
    Bind(s.get(), 2, job->name);
    Bind(s.get(), 3, job->sql_text);
    sqlite3_bind_int(s.get(), 4, job->timeout_s);
    BindPolicy(s.get(), 5, job->policy);
    const int rc = sqlite3_step(s.get());
    if (rc == SQLITE_CONSTRAINT) return error::CONFLICT;
    if (rc != SQLITE_DONE) return error::INTERNAL_ERROR;
    return GetJobNoLock(job->job_id, job);
}
int TaskStoreSqlite::ListJobs(int page, int page_size, const std::string& search, std::vector<JobDefinition>* items,
                              int64_t* total) {
    std::lock_guard<std::mutex> lock(db_mu_);
    items->clear();
    auto count = Prepare(db_, "SELECT count(*) FROM durable_jobs WHERE instr(name,?1)>0");
    if (!count) return error::INTERNAL_ERROR;
    Bind(count.get(), 1, search);
    if (sqlite3_step(count.get()) != SQLITE_ROW) return error::INTERNAL_ERROR;
    *total = sqlite3_column_int64(count.get(), 0);
    auto s = Prepare(db_, std::string("SELECT ") + kJobColumns +
                              " FROM durable_jobs j WHERE instr(j.name,?1)>0 ORDER BY j.rowid DESC LIMIT ?2 OFFSET ?3");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, search);
    sqlite3_bind_int(s.get(), 2, page_size);
    sqlite3_bind_int64(s.get(), 3, static_cast<int64_t>(page - 1) * page_size);
    int rc;
    while ((rc = sqlite3_step(s.get())) == SQLITE_ROW) items->push_back(ReadJob(s.get()));
    return rc == SQLITE_DONE ? error::OK : error::INTERNAL_ERROR;
}
int TaskStoreSqlite::UpdateJob(JobDefinition* job) {
    std::lock_guard<std::mutex> lock(db_mu_);
    auto s = Prepare(
        db_,
        "UPDATE durable_jobs SET name=?1,sql_text=?2,timeout_s=?3,revision=revision+1,updated_at=CURRENT_TIMESTAMP,"
        "auto_start=?6,max_retries=?7,retry_interval_s=?8,anchor_id='',recovery_state='idle',trigger_kind='',"
        "reason='',last_error='',retries=0,next_retry_at=0,evidence='{}',needs_ack=0 "
        "WHERE job_id=?4 AND revision=?5 AND desired_state='stopped' AND NOT EXISTS(SELECT 1 FROM durable_job_runs r "
        "JOIN tasks t "
        "ON t.task_id=r.task_id WHERE r.job_id=?4 AND t.status IN ('pending','running'))");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, job->name);
    Bind(s.get(), 2, job->sql_text);
    sqlite3_bind_int(s.get(), 3, job->timeout_s);
    Bind(s.get(), 4, job->job_id);
    sqlite3_bind_int64(s.get(), 5, job->revision);
    BindPolicy(s.get(), 6, job->policy);
    const int rc = sqlite3_step(s.get());
    if (rc == SQLITE_CONSTRAINT) return error::CONFLICT;
    if (rc != SQLITE_DONE) return error::INTERNAL_ERROR;
    if (sqlite3_changes(db_) == 0) return error::CONFLICT;
    return GetJobNoLock(job->job_id, job);
}
int TaskStoreSqlite::DeleteJob(const std::string& id, int64_t revision) {
    std::lock_guard<std::mutex> lock(db_mu_);
    auto s = Prepare(
        db_,
        "DELETE FROM durable_jobs WHERE job_id=?1 AND revision=?2 AND desired_state='stopped' AND NOT EXISTS(SELECT 1 "
        "FROM durable_job_runs r JOIN tasks t ON t.task_id=r.task_id WHERE r.job_id=?1 AND t.status IN "
        "('pending','running'))");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, id);
    sqlite3_bind_int64(s.get(), 2, revision);
    if (sqlite3_step(s.get()) != SQLITE_DONE) return error::INTERNAL_ERROR;
    return sqlite3_changes(db_) == 1 ? error::OK : error::CONFLICT;
}
int TaskStoreSqlite::ClaimJobRun(const JobDefinition& expected, const TaskCreateParams& params,
                                 const std::string& bindings, const JobLaunch& launch) {
    const auto& id = expected.job_id;
    const auto revision = expected.revision;
    std::lock_guard<std::mutex> lock(db_mu_);
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) return error::INTERNAL_ERROR;
    Transaction transaction{db_};
    JobDefinition job;
    int rc = GetJobNoLock(id, &job);
    if (rc != error::OK) return rc;
    if (job.revision != revision || !job.active_task_id.empty()) return error::CONFLICT;
    const auto& d = job.decision;
    if (d.task_id != expected.decision.task_id || d.state != expected.decision.state) return error::CONFLICT;
    const bool manual = launch.trigger == "manual", retry = launch.trigger == "retry";
    if (manual) {
        if (job.desired_state != "stopped" ||
            ((d.needs_ack || !launch.acknowledged_task_id.empty()) && launch.acknowledged_task_id != d.task_id))
            return error::CONFLICT;
    } else if (job.desired_state != "running" ||
               (retry ? (d.state != "waiting_retry" || d.next_retry_at > launch.now ||
                         d.retries >= job.policy.max_retries)
                      : (launch.trigger != "service_restart" || !job.policy.auto_start || d.state != "evaluating" ||
                         d.reason != "PROCESS_RESTART")))
        return error::CONFLICT;
    auto create = params;
    create.request_sql = job.sql_text;
    create.raw_sql_text = job.sql_text;
    create.timeout_s = job.timeout_s;
    create.sql_count = 1;
    if (CreateTaskNoLock(create) != 0) return error::INTERNAL_ERROR;
    auto s = Prepare(db_,
                     "INSERT INTO durable_job_runs(task_id,job_id,revision,name,sql_text,timeout_s,bindings_json,"
                     "auto_start,max_retries,retry_interval_s,trigger_kind,previous_task_id,evidence) "
                     "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13)");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, params.task_id);
    Bind(s.get(), 2, id);
    sqlite3_bind_int64(s.get(), 3, revision);
    Bind(s.get(), 4, job.name);
    Bind(s.get(), 5, job.sql_text);
    sqlite3_bind_int(s.get(), 6, job.timeout_s);
    Bind(s.get(), 7, bindings);
    BindPolicy(s.get(), 8, job.policy);
    Bind(s.get(), 11, launch.trigger);
    Bind(s.get(), 12, d.task_id.empty() ? job.last_task_id : d.task_id);
    Bind(s.get(), 13, launch.evidence);
    if (sqlite3_step(s.get()) != SQLITE_DONE) return error::INTERNAL_ERROR;
    auto mark = Prepare(db_,
                        "UPDATE durable_jobs SET has_runs=1,desired_state='running',anchor_id=?2,"
                        "recovery_state='dispatched',trigger_kind=?3,reason='',last_error=CASE WHEN ?3='manual' THEN "
                        "'' ELSE last_error END,"
                        "retries=?4,next_retry_at=0,evidence=?5,needs_ack=0 WHERE job_id=?1");
    if (!mark) return error::INTERNAL_ERROR;
    Bind(mark.get(), 1, id);
    Bind(mark.get(), 2, params.task_id);
    Bind(mark.get(), 3, launch.trigger);
    sqlite3_bind_int(mark.get(), 4, manual ? 0 : d.retries + retry);
    Bind(mark.get(), 5, launch.evidence);
    if (sqlite3_step(mark.get()) != SQLITE_DONE) return error::INTERNAL_ERROR;
    return transaction.Commit();
}
int TaskStoreSqlite::GetJobRun(const std::string& task_id, JobRun* run) {
    std::lock_guard<std::mutex> lock(db_mu_);
    auto s = Prepare(db_, std::string("SELECT ") + kRunColumns + " FROM durable_job_runs r WHERE r.task_id=?1");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, task_id);
    const int rc = sqlite3_step(s.get());
    if (rc != SQLITE_ROW) return rc == SQLITE_DONE ? error::NOT_FOUND : error::INTERNAL_ERROR;
    *run = ReadRun(s.get());
    return error::OK;
}
int TaskStoreSqlite::ListJobRuns(const std::string& id, int page, int page_size, std::vector<JobRun>* items,
                                 int64_t* total) {
    std::lock_guard<std::mutex> lock(db_mu_);
    items->clear();
    auto count = Prepare(db_, "SELECT count(*) FROM durable_job_runs WHERE job_id=?1");
    if (!count) return error::INTERNAL_ERROR;
    Bind(count.get(), 1, id);
    if (sqlite3_step(count.get()) != SQLITE_ROW) return error::INTERNAL_ERROR;
    *total = sqlite3_column_int64(count.get(), 0);
    auto s = Prepare(db_, std::string("SELECT ") + kRunColumns +
                              " FROM durable_job_runs r WHERE r.job_id=?1 ORDER BY r.rowid DESC LIMIT ?2 OFFSET ?3");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, id);
    sqlite3_bind_int(s.get(), 2, page_size);
    sqlite3_bind_int64(s.get(), 3, static_cast<int64_t>(page - 1) * page_size);
    int rc;
    while ((rc = sqlite3_step(s.get())) == SQLITE_ROW) items->push_back(ReadRun(s.get()));
    return rc == SQLITE_DONE ? error::OK : error::INTERNAL_ERROR;
}
int TaskStoreSqlite::ListActiveJobRuns(std::vector<JobRun>* items) {
    std::lock_guard<std::mutex> lock(db_mu_);
    items->clear();
    auto s = Prepare(db_, std::string("SELECT ") + kRunColumns +
                              " FROM durable_job_runs r JOIN tasks t "
                              "ON t.task_id=r.task_id WHERE t.status IN ('pending','running') ORDER BY r.rowid");
    if (!s) return error::INTERNAL_ERROR;
    int rc;
    while ((rc = sqlite3_step(s.get())) == SQLITE_ROW) items->push_back(ReadRun(s.get()));
    return rc == SQLITE_DONE ? error::OK : error::INTERNAL_ERROR;
}
int TaskStoreSqlite::SetJobRunDispatch(const std::string& task_id, const std::string& state) {
    std::lock_guard<std::mutex> lock(db_mu_);
    auto s = Prepare(db_, "UPDATE durable_job_runs SET dispatch_state=?1 WHERE task_id=?2");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, state);
    Bind(s.get(), 2, task_id);
    return sqlite3_step(s.get()) == SQLITE_DONE && sqlite3_changes(db_) == 1 ? error::OK : error::INTERNAL_ERROR;
}
int TaskStoreSqlite::SetJobRunControl(const std::string& task_id, const std::string& control) {
    std::lock_guard<std::mutex> lock(db_mu_);
    auto s = Prepare(
        db_,
        "UPDATE durable_job_runs SET control_requested=CASE WHEN control_requested='cancel' THEN 'cancel' "
        "ELSE ?1 END WHERE task_id=?2 AND dispatch_state='accepted' AND EXISTS(SELECT 1 FROM tasks t "
        "JOIN durable_jobs j ON j.anchor_id=t.task_id WHERE t.task_id=?2 AND t.status IN ('running','pending'))");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, control);
    Bind(s.get(), 2, task_id);
    if (sqlite3_step(s.get()) != SQLITE_DONE) return error::INTERNAL_ERROR;
    return sqlite3_changes(db_) == 1 ? error::OK : error::CONFLICT;
}
int TaskStoreSqlite::ListRecoveringJobs(std::vector<JobDefinition>* jobs) {
    std::lock_guard<std::mutex> lock(db_mu_);
    jobs->clear();
    auto s = Prepare(db_, std::string("SELECT ") + kJobColumns +
                              " FROM durable_jobs j WHERE desired_state='running' "
                              "AND recovery_state IN ('evaluating','waiting_retry')");
    if (!s) return error::INTERNAL_ERROR;
    int rc;
    while ((rc = sqlite3_step(s.get())) == SQLITE_ROW) jobs->push_back(ReadJob(s.get()));
    return rc == SQLITE_DONE ? error::OK : error::INTERNAL_ERROR;
}
int TaskStoreSqlite::DecideJob(const JobDefinition& expected, const JobDecision& d) {
    std::lock_guard<std::mutex> lock(db_mu_);
    auto s = Prepare(db_,
                     "UPDATE durable_jobs SET recovery_state=?1,reason=?2,last_error=?3,next_retry_at=?4,"
                     "evidence=?5,needs_ack=?6,desired_state=CASE WHEN ?1 IN ('evaluating','waiting_retry') THEN "
                     "'running' ELSE 'stopped' END,"
                     "trigger_kind=?7 WHERE job_id=?8 AND revision=?9 AND anchor_id=?10 AND recovery_state=?11 "
                     "AND desired_state='running' AND recovery_state IN ('evaluating','waiting_retry')");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, d.state);
    Bind(s.get(), 2, d.reason);
    Bind(s.get(), 3, d.last_error);
    sqlite3_bind_int64(s.get(), 4, d.next_retry_at);
    Bind(s.get(), 5, d.evidence);
    sqlite3_bind_int(s.get(), 6, d.needs_ack);
    Bind(s.get(), 7, d.trigger);
    Bind(s.get(), 8, expected.job_id);
    sqlite3_bind_int64(s.get(), 9, expected.revision);
    Bind(s.get(), 10, expected.decision.task_id);
    Bind(s.get(), 11, expected.decision.state);
    if (sqlite3_step(s.get()) != SQLITE_DONE) return error::INTERNAL_ERROR;
    return sqlite3_changes(db_) == 1 ? error::OK : error::CONFLICT;
}
int TaskStoreSqlite::RecordJobEvidence(const std::string& task_id, const std::string& evidence) {
    std::lock_guard<std::mutex> lock(db_mu_);
    auto s = Prepare(db_,
                     "UPDATE durable_job_runs SET evidence=?1 WHERE task_id=?2 AND EXISTS(SELECT 1 FROM tasks "
                     "WHERE task_id=?2 AND status IN ('running','pending'))");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, evidence);
    Bind(s.get(), 2, task_id);
    return sqlite3_step(s.get()) == SQLITE_DONE && sqlite3_changes(db_) == 1 ? error::OK : error::INTERNAL_ERROR;
}
}  // namespace flowsql::task
