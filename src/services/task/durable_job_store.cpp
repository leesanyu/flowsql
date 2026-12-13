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
    "1),''),j.has_runs";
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
    return job;
}
const char* kRunColumns =
    "r.job_id,r.revision,r.name,r.sql_text,r.timeout_s,r.task_id,r.bindings_json,r.dispatch_state,r.control_requested";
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
    return run;
}
}  // namespace

int TaskStoreSqlite::EnsureJobSchemaNoLock() {
    const char* sql =
        "CREATE TABLE IF NOT EXISTS durable_jobs("
        "job_id TEXT PRIMARY KEY,revision INTEGER NOT NULL,name TEXT NOT NULL UNIQUE,"
        "sql_text TEXT NOT NULL,timeout_s INTEGER NOT NULL,"
        "created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,updated_at TEXT NOT NULL DEFAULT "
        "CURRENT_TIMESTAMP,has_runs INTEGER NOT NULL DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS durable_job_runs("
        "task_id TEXT PRIMARY KEY REFERENCES tasks(task_id) ON DELETE CASCADE,job_id TEXT NOT NULL,"
        "revision INTEGER NOT NULL,name TEXT NOT NULL,sql_text TEXT NOT NULL,timeout_s INTEGER NOT NULL,"
        "bindings_json TEXT NOT NULL,dispatch_state TEXT NOT NULL DEFAULT 'submitting',"
        "control_requested TEXT NOT NULL DEFAULT '');"
        "CREATE INDEX IF NOT EXISTS durable_job_runs_job ON durable_job_runs(job_id);";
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
    auto s = Prepare(db_, "INSERT INTO durable_jobs(job_id,revision,name,sql_text,timeout_s) VALUES(?1,1,?2,?3,?4)");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, job->job_id);
    Bind(s.get(), 2, job->name);
    Bind(s.get(), 3, job->sql_text);
    sqlite3_bind_int(s.get(), 4, job->timeout_s);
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
        "UPDATE durable_jobs SET name=?1,sql_text=?2,timeout_s=?3,revision=revision+1,updated_at=CURRENT_TIMESTAMP "
        "WHERE job_id=?4 AND revision=?5 AND NOT EXISTS(SELECT 1 FROM durable_job_runs r JOIN tasks t "
        "ON t.task_id=r.task_id WHERE r.job_id=?4 AND t.status IN ('pending','running'))");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, job->name);
    Bind(s.get(), 2, job->sql_text);
    sqlite3_bind_int(s.get(), 3, job->timeout_s);
    Bind(s.get(), 4, job->job_id);
    sqlite3_bind_int64(s.get(), 5, job->revision);
    const int rc = sqlite3_step(s.get());
    if (rc == SQLITE_CONSTRAINT) return error::CONFLICT;
    if (rc != SQLITE_DONE) return error::INTERNAL_ERROR;
    if (sqlite3_changes(db_) == 0) return error::CONFLICT;
    return GetJobNoLock(job->job_id, job);
}
int TaskStoreSqlite::DeleteJob(const std::string& id, int64_t revision) {
    std::lock_guard<std::mutex> lock(db_mu_);
    auto s = Prepare(db_,
                     "DELETE FROM durable_jobs WHERE job_id=?1 AND revision=?2 AND NOT EXISTS(SELECT 1 "
                     "FROM durable_job_runs r JOIN tasks t ON t.task_id=r.task_id WHERE r.job_id=?1 AND t.status IN "
                     "('pending','running'))");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, id);
    sqlite3_bind_int64(s.get(), 2, revision);
    if (sqlite3_step(s.get()) != SQLITE_DONE) return error::INTERNAL_ERROR;
    return sqlite3_changes(db_) == 1 ? error::OK : error::CONFLICT;
}
int TaskStoreSqlite::ClaimJobRun(const std::string& id, int64_t revision, const TaskCreateParams& params,
                                 const std::string& bindings) {
    std::lock_guard<std::mutex> lock(db_mu_);
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) return error::INTERNAL_ERROR;
    Transaction transaction{db_};
    JobDefinition job;
    int rc = GetJobNoLock(id, &job);
    if (rc != error::OK) return rc;
    if (job.revision != revision || !job.active_task_id.empty()) return error::CONFLICT;
    auto create = params;
    create.request_sql = job.sql_text;
    create.raw_sql_text = job.sql_text;
    create.timeout_s = job.timeout_s;
    create.sql_count = 1;
    if (CreateTaskNoLock(create) != 0) return error::INTERNAL_ERROR;
    auto s = Prepare(db_,
                     "INSERT INTO durable_job_runs(task_id,job_id,revision,name,sql_text,timeout_s,bindings_json) "
                     "VALUES(?1,?2,?3,?4,?5,?6,?7)");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, params.task_id);
    Bind(s.get(), 2, id);
    sqlite3_bind_int64(s.get(), 3, revision);
    Bind(s.get(), 4, job.name);
    Bind(s.get(), 5, job.sql_text);
    sqlite3_bind_int(s.get(), 6, job.timeout_s);
    Bind(s.get(), 7, bindings);
    if (sqlite3_step(s.get()) != SQLITE_DONE) return error::INTERNAL_ERROR;
    auto mark = Prepare(db_, "UPDATE durable_jobs SET has_runs=1 WHERE job_id=?1");
    if (!mark) return error::INTERNAL_ERROR;
    Bind(mark.get(), 1, id);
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
    auto s = Prepare(db_,
                     "UPDATE durable_job_runs SET control_requested=CASE WHEN control_requested='cancel' THEN 'cancel' "
                     "ELSE ?1 END WHERE task_id=?2");
    if (!s) return error::INTERNAL_ERROR;
    Bind(s.get(), 1, control);
    Bind(s.get(), 2, task_id);
    return sqlite3_step(s.get()) == SQLITE_DONE && sqlite3_changes(db_) == 1 ? error::OK : error::INTERNAL_ERROR;
}
}  // namespace flowsql::task
