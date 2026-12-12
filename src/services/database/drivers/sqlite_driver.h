// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef _FLOWSQL_SERVICES_DATABASE_DRIVERS_SQLITE_DRIVER_H_
#define _FLOWSQL_SERVICES_DATABASE_DRIVERS_SQLITE_DRIVER_H_

#include <framework/interfaces/idatabase_exploration.h>
#include <sqlite3.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include "../atomic_target.h"
#include "../capability_interfaces.h"
#include "../connection_pool.h"
#include "../db_session.h"
#include "../relation_db_session.h"
#include "../snapshot_read.h"

namespace flowsql {
namespace database {

// SQLite Traits
struct SqliteTraits {
    using ConnectionType = sqlite3*;
    using StatementType = sqlite3_stmt*;
    using ResultType = sqlite3_stmt*;
    using BindType = void*;
};

// 前向声明
class SqliteSession;
class SqliteResultSet;

// SqliteDriver — SQLite 数据库驱动
// 使用 FULLMUTEX 模式保证多线程安全，WAL 模式提升并发读写性能
class __attribute__((visibility("default"))) SqliteDriver : public IDbDriver,
                                                            public IDbSessionFactoryProvider,
                                                            public AtomicTargetConfiguration {
 public:
    SqliteDriver() = default;
    ~SqliteDriver() override;

    // IDbDriver 实现
    int Connect(const std::unordered_map<std::string, std::string>& params) override;
    int Disconnect() override;
    bool IsConnected() override { return pool_ != nullptr; }
    const char* DriverName() override { return "sqlite"; }
    const char* LastError() override { return last_error_.c_str(); }
    bool Ping() override;

    // 连接池相关
    std::shared_ptr<IDbSession> CreateSession() override;
    void ReturnToPool(sqlite3* db);

 private:
    // 连接池
    std::unique_ptr<ConnectionPool<sqlite3*>> pool_;

    std::string db_path_;
    bool readonly_ = false;
    std::string last_error_;
};

// SQLite 结果集实现
class SqliteResultSet : public IResultSet {
 public:
    SqliteResultSet(sqlite3_stmt* stmt, std::function<void(sqlite3_stmt*)> free_func);
    ~SqliteResultSet() override;

    int FieldCount() override;
    const char* FieldName(int index) const override;
    int FieldType(int index) const override;
    int FieldLength(int index) override;
    bool HasNext() override;
    bool Next() override;
    const char* ReadError() const override { return read_error_.empty() ? nullptr : read_error_.c_str(); }
    int GetInt(int index, int* value) override;
    int GetInt64(int index, int64_t* value) override;
    int GetDouble(int index, double* value) override;
    int GetString(int index, const char** value, size_t* len) override;
    bool IsNull(int index) override;

 protected:
    // 仅供同驱动内部（InferSchema）访问底层 stmt，不对外暴露
    sqlite3_stmt* GetStmt() const { return stmt_; }
    friend class SqliteSession;

 private:
    sqlite3_stmt* stmt_;
    std::function<void(sqlite3_stmt*)> free_func_;
    bool has_next_;
    bool fetched_;
    std::string read_error_;
};

// SQLite Session 实现
class SqliteSession : public RelationDbSessionBase<SqliteTraits>,
                      public IDbSnapshotSession,
                      public IDatabaseExplorationSession {
 public:
    SqliteSession(SqliteDriver* driver, sqlite3* db);
    ~SqliteSession() override;
    int BeginSnapshot(const DatabaseSnapshotOptions& options) override;
    int SnapshotPage(const char* sql, const DatabaseParameter* parameters, size_t count,
                     std::shared_ptr<arrow::Schema> expected, uint32_t rows, uint64_t bytes,
                     std::shared_ptr<arrow::RecordBatch>* output) override;
    void CancelSnapshot() override;
    int Query(const char* sql, const DatabaseParameter* parameters, size_t parameter_count, uint32_t max_rows,
              uint64_t max_bytes, ExplorationResult* output) override;
    void Cancel() override { CancelSnapshot(); }
    std::string QueryError() const override { return last_error_; }
    int ExecutePrepared(const char* sql, const DatabaseParameter* parameters, size_t parameter_count) override;
    int ExecutePreparedBatch(const char* sql, const DatabaseParameter* parameters, size_t parameters_per_execution,
                             size_t execution_count) override;

 protected:
    // 钩子方法实现
    sqlite3_stmt* PrepareStatement(sqlite3* db, const char* sql, std::string* error) override;
    int ExecuteStatement(sqlite3_stmt* stmt, std::string* error) override;
    sqlite3_stmt* GetResultMetadata(sqlite3_stmt* stmt, std::string* error) override;
    std::string GetDriverError(sqlite3* db) override;
    void FreeResult(sqlite3_stmt* result) override;
    void FreeStatement(sqlite3_stmt* stmt) override;
    bool PingImpl(sqlite3* db) override;
    void ReturnConnection(sqlite3* db) override;

    // 工厂方法
    IResultSet* CreateResultSet(sqlite3_stmt* stmt, std::function<void(sqlite3_stmt*)> free_func) override;
    IBatchReader* CreateBatchReader(IResultSet* result, std::shared_ptr<arrow::Schema> schema) override;
    IBatchWriter* CreateBatchWriter(const char* table) override;
    std::shared_ptr<arrow::Schema> InferSchema(IResultSet* result, std::string* error) override;
};

}  // namespace database
}  // namespace flowsql

#endif  // _FLOWSQL_SERVICES_DATABASE_DRIVERS_SQLITE_DRIVER_H_
