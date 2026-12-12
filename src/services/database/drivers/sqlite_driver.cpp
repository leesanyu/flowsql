// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "sqlite_driver.h"

#include "../relation_adapters.h"

#include <arrow/api.h>
#include <arrow/io/memory.h>
#include <arrow/ipc/reader.h>
#include <arrow/ipc/writer.h>

#include <common/log.h>
#include <cstdio>
#include <cstring>
#include <limits>

namespace flowsql {
namespace database {
namespace {

int BindSqliteParameters(sqlite3_stmt* statement, const DatabaseParameter* parameters, size_t parameter_count,
                         std::string* error) {
    if (parameter_count > static_cast<size_t>(std::numeric_limits<int>::max())) {
        *error = "prepared command parameter count exceeds SQLite limit";
        return -1;
    }
    if (sqlite3_bind_parameter_count(statement) != static_cast<int>(parameter_count)) {
        *error = "prepared command parameter count mismatch";
        return -1;
    }
    for (size_t index = 0; index < parameter_count; ++index) {
        const auto& parameter = parameters[index];
        const int position = static_cast<int>(index + 1);
        int rc = SQLITE_MISUSE;
        switch (parameter.kind) {
            case DatabaseParameterKind::kNull:
                rc = sqlite3_bind_null(statement, position);
                break;
            case DatabaseParameterKind::kInt64:
                rc = sqlite3_bind_int64(statement, position, parameter.int64_value);
                break;
            case DatabaseParameterKind::kUInt64: {
                const std::string value = std::to_string(parameter.uint64_value);
                rc = sqlite3_bind_text(statement, position, value.c_str(), static_cast<int>(value.size()),
                                       SQLITE_TRANSIENT);
                break;
            }
            case DatabaseParameterKind::kDouble:
                rc = sqlite3_bind_double(statement, position, parameter.double_value);
                break;
            case DatabaseParameterKind::kString:
                if ((!parameter.data && parameter.size != 0) ||
                    parameter.size > static_cast<size_t>(std::numeric_limits<int>::max())) {
                    rc = SQLITE_MISUSE;
                } else {
                    const auto* value = parameter.data ? static_cast<const char*>(parameter.data) : "";
                    rc = sqlite3_bind_text(statement, position, value, static_cast<int>(parameter.size),
                                           SQLITE_TRANSIENT);
                }
                break;
            case DatabaseParameterKind::kBlob:
                if ((!parameter.data && parameter.size != 0) ||
                    parameter.size > static_cast<size_t>(std::numeric_limits<int>::max())) {
                    rc = SQLITE_MISUSE;
                } else if (parameter.size == 0) {
                    rc = sqlite3_bind_zeroblob(statement, position, 0);
                } else {
                    rc = sqlite3_bind_blob(statement, position, parameter.data, static_cast<int>(parameter.size),
                                           SQLITE_TRANSIENT);
                }
                break;
        }
        if (rc != SQLITE_OK) {
            *error = sqlite3_errstr(rc);
            return -1;
        }
    }
    return 0;
}

}  // namespace

// ==================== SqliteResultSet 实现 ====================

SqliteResultSet::SqliteResultSet(sqlite3_stmt* stmt, std::function<void(sqlite3_stmt*)> free_func)
    : stmt_(stmt), free_func_(free_func), has_next_(true), fetched_(false) {}

SqliteResultSet::~SqliteResultSet() {
    if (stmt_ && free_func_) {
        free_func_(stmt_);
    }
}

int SqliteResultSet::FieldCount() { return stmt_ ? sqlite3_column_count(stmt_) : 0; }

const char* SqliteResultSet::FieldName(int index) const {
    if (!stmt_) return nullptr;
    return (index >= 0 && index < sqlite3_column_count(stmt_)) ? sqlite3_column_name(stmt_, index) : nullptr;
}

int SqliteResultSet::FieldType(int index) const {
    if (!stmt_) return 0;
    return (index >= 0 && index < sqlite3_column_count(stmt_)) ? sqlite3_column_type(stmt_, index) : 0;
}

int SqliteResultSet::FieldLength(int index) { return 0; }

bool SqliteResultSet::HasNext() { return has_next_; }

bool SqliteResultSet::Next() {
    if (!stmt_ || !has_next_) return false;

    int rc = sqlite3_step(stmt_);
    if (rc == SQLITE_ROW) {
        fetched_ = true;
        return true;
    }
    if (rc != SQLITE_DONE) read_error_ = sqlite3_errmsg(sqlite3_db_handle(stmt_));
    has_next_ = false;
    fetched_ = false;
    return false;
}

int SqliteResultSet::GetInt(int index, int* value) {
    if (!stmt_ || !fetched_) return -1;
    if (index < 0 || index >= sqlite3_column_count(stmt_)) return -1;
    if (sqlite3_column_type(stmt_, index) == SQLITE_NULL) return -1;
    *value = sqlite3_column_int(stmt_, index);
    return 0;
}

int SqliteResultSet::GetInt64(int index, int64_t* value) {
    if (!stmt_ || !fetched_) return -1;
    if (index < 0 || index >= sqlite3_column_count(stmt_)) return -1;
    if (sqlite3_column_type(stmt_, index) == SQLITE_NULL) return -1;
    *value = sqlite3_column_int64(stmt_, index);
    return 0;
}

int SqliteResultSet::GetDouble(int index, double* value) {
    if (!stmt_ || !fetched_) return -1;
    if (index < 0 || index >= sqlite3_column_count(stmt_)) return -1;
    if (sqlite3_column_type(stmt_, index) == SQLITE_NULL) return -1;
    *value = sqlite3_column_double(stmt_, index);
    return 0;
}

int SqliteResultSet::GetString(int index, const char** val, size_t* len) {
    if (!stmt_ || !fetched_) return -1;
    if (index < 0 || index >= sqlite3_column_count(stmt_)) return -1;
    if (sqlite3_column_type(stmt_, index) == SQLITE_NULL) return -1;
    *val = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, index));
    if (len) *len = sqlite3_column_bytes(stmt_, index);
    return 0;
}

bool SqliteResultSet::IsNull(int index) {
    if (!stmt_ || !fetched_) return true;
    if (index < 0 || index >= sqlite3_column_count(stmt_)) return true;
    return sqlite3_column_type(stmt_, index) == SQLITE_NULL;
}

// ==================== SqliteSession 实现 ====================

SqliteSession::SqliteSession(SqliteDriver* driver, sqlite3* db) : RelationDbSessionBase<SqliteTraits>(driver, db) {}

SqliteSession::~SqliteSession() {
    if (conn_) {
        if (snapshot_transaction_) {
            sqlite3_exec(conn_, "ROLLBACK", nullptr, nullptr, nullptr);
            sqlite3_exec(conn_, "PRAGMA query_only=OFF", nullptr, nullptr, nullptr);
            sqlite3_progress_handler(conn_, 0, nullptr, nullptr);
        }
        ReturnConnection(conn_);
        conn_ = nullptr;
    }
}

int SqliteSession::ExecutePrepared(const char* sql, const DatabaseParameter* parameters, size_t parameter_count) {
    last_error_.clear();
    if (!sql || (parameter_count != 0 && !parameters)) {
        last_error_ = "invalid prepared command";
        return -1;
    }
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(conn_, sql, -1, &statement, nullptr) != SQLITE_OK) {
        last_error_ = sqlite3_errmsg(conn_);
        return -1;
    }
    const auto finalize = [&] { sqlite3_finalize(statement); };
    if (BindSqliteParameters(statement, parameters, parameter_count, &last_error_) != 0) {
        finalize();
        return -1;
    }
    const int rc = sqlite3_step(statement);
    if (rc != SQLITE_DONE) {
        last_error_ = sqlite3_errmsg(conn_);
        finalize();
        return -1;
    }
    const int changed = sqlite3_changes(conn_);
    finalize();
    return changed;
}

int SqliteSession::ExecutePreparedBatch(const char* sql, const DatabaseParameter* parameters,
                                        size_t parameters_per_execution, size_t execution_count) {
    last_error_.clear();
    if (!sql || parameters_per_execution > static_cast<size_t>(std::numeric_limits<int>::max()) ||
        (execution_count != 0 && (!parameters || parameters_per_execution == 0)) ||
        (execution_count != 0 && parameters_per_execution > std::numeric_limits<size_t>::max() / execution_count)) {
        last_error_ = "invalid prepared batch";
        return -1;
    }
    if (execution_count == 0) return 0;
    if (BeginTransaction() != 0) return -1;

    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(conn_, sql, -1, &statement, nullptr) != SQLITE_OK) {
        last_error_ = sqlite3_errmsg(conn_);
        const std::string failure = last_error_;
        RollbackTransaction();
        last_error_ = failure;
        return -1;
    }
    int64_t changed = 0;
    for (size_t execution = 0; execution < execution_count; ++execution) {
        const auto* row = parameters + execution * parameters_per_execution;
        if (BindSqliteParameters(statement, row, parameters_per_execution, &last_error_) != 0 ||
            sqlite3_step(statement) != SQLITE_DONE) {
            if (last_error_.empty()) last_error_ = sqlite3_errmsg(conn_);
            sqlite3_finalize(statement);
            const std::string failure = last_error_;
            RollbackTransaction();
            last_error_ = failure;
            return -1;
        }
        changed += sqlite3_changes(conn_);
        if (sqlite3_reset(statement) != SQLITE_OK || sqlite3_clear_bindings(statement) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(conn_);
            sqlite3_finalize(statement);
            const std::string failure = last_error_;
            RollbackTransaction();
            last_error_ = failure;
            return -1;
        }
    }
    sqlite3_finalize(statement);
    if (CommitTransaction() != 0) {
        const std::string failure = last_error_;
        RollbackTransaction();
        last_error_ = failure;
        return -1;
    }
    return changed > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max() : static_cast<int>(changed);
}

sqlite3_stmt* SqliteSession::PrepareStatement(sqlite3* db, const char* sql, std::string* error) {
    if (!db) {
        *error = "null connection";
        return nullptr;
    }

    sqlite3_stmt* stmt = nullptr;
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    if (rc != SQLITE_OK) {
        *error = sqlite3_errmsg(db);
        return nullptr;
    }

    return stmt;
}

int SqliteSession::ExecuteStatement(sqlite3_stmt* stmt, std::string* error) {
    if (!stmt) {
        *error = "null statement";
        return -1;
    }

    // SELECT 语句（有列）不预先 step，让 ResultSet 自己迭代
    if (sqlite3_column_count(stmt) > 0) return 0;

    // 非 SELECT（INSERT/UPDATE/DELETE/DDL）
    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        *error = sqlite3_errmsg(sqlite3_db_handle(stmt));
        return -1;
    }

    return 0;
}

sqlite3_stmt* SqliteSession::GetResultMetadata(sqlite3_stmt* stmt, std::string* error) {
    (void)error;
    return stmt;
}

std::string SqliteSession::GetDriverError(sqlite3* db) {
    if (!db) return "null connection";
    return sqlite3_errmsg(db);
}

void SqliteSession::FreeResult(sqlite3_stmt* result) {
    if (result) {
        sqlite3_finalize(result);
    }
}

void SqliteSession::FreeStatement(sqlite3_stmt* stmt) {
    if (stmt) {
        sqlite3_finalize(stmt);
    }
}

bool SqliteSession::PingImpl(sqlite3* db) {
    if (!db) return false;
    char* errmsg = nullptr;
    int rc = sqlite3_exec(db, "SELECT 1;", nullptr, nullptr, &errmsg);
    if (errmsg) sqlite3_free(errmsg);
    return rc == SQLITE_OK;
}

void SqliteSession::ReturnConnection(sqlite3* db) {
    auto* sqlite_driver = static_cast<SqliteDriver*>(this->driver_);
    if (sqlite_driver) {
        sqlite_driver->ReturnToPool(db);
    }
}

IResultSet* SqliteSession::CreateResultSet(sqlite3_stmt* stmt, std::function<void(sqlite3_stmt*)> free_func) {
    return new SqliteResultSet(stmt, free_func);
}

IBatchReader* SqliteSession::CreateBatchReader(IResultSet* result, std::shared_ptr<arrow::Schema> schema) {
    return new RelationBatchReader(shared_from_this(), result, schema);
}

// ==================== SqliteBatchWriter 实现 ====================

class SqliteBatchWriter : public RelationBatchWriterBase {
 public:
    SqliteBatchWriter(std::shared_ptr<IDbSession> session, const char* table)
        : RelationBatchWriterBase(std::move(session), table) {}

 protected:
    // SQLite 用双引号包裹标识符，内部双引号用 "" 转义
    std::string QuoteIdentifier(const std::string& name) override {
        std::string result = "\"";
        for (char c : name) {
            if (c == '"')
                result += "\"\"";
            else
                result += c;
        }
        result += "\"";
        return result;
    }

    int CreateTable(std::shared_ptr<arrow::Schema> schema) override {
        std::string ddl = "CREATE TABLE IF NOT EXISTS " + QuoteIdentifier(table_) + " (";
        for (int i = 0; i < schema->num_fields(); ++i) {
            if (i > 0) ddl += ", ";
            ddl += QuoteIdentifier(schema->field(i)->name()) + " ";
            auto type_id = schema->field(i)->type()->id();
            if (type_id == arrow::Type::INT32 || type_id == arrow::Type::INT64)
                ddl += "BIGINT";
            else if (type_id == arrow::Type::FLOAT || type_id == arrow::Type::DOUBLE)
                ddl += "REAL";
            else if (type_id == arrow::Type::BINARY)
                ddl += "BLOB";
            else
                ddl += "TEXT";
        }
        ddl += ")";
        if (session_->ExecuteSql(ddl.c_str()) < 0) {
            last_error_ = std::string("CREATE TABLE failed: ") + session_->GetLastError();
            return -1;
        }
        return 0;
    }

    int InsertBatch(std::shared_ptr<arrow::RecordBatch> batch) override {
        if (batch->num_rows() == 0) return 0;

        // SQLite 逐行写入当前批次，BINARY 使用十六进制字面量
        // 字符串转义：' → ''（SQL 标准），BINARY 用 X'...' 十六进制字面量
        auto quote_string = [](const std::string& s) -> std::string {
            std::string r = "'";
            for (char c : s) {
                if (c == '\'')
                    r += "''";
                else
                    r += c;
            }
            r += "'";
            return r;
        };

        std::string prefix = "INSERT INTO " + QuoteIdentifier(table_) + " VALUES ";
        for (int64_t row = 0; row < batch->num_rows(); ++row) {
            // BINARY 列需要特殊处理（X'...' 格式），不能走通用 BuildRowValues
            std::string values = "(";
            for (int col = 0; col < batch->num_columns(); ++col) {
                if (col > 0) values += ", ";
                auto array = batch->column(col);
                if (array->IsNull(row)) {
                    values += "NULL";
                } else if (array->type()->id() == arrow::Type::BINARY) {
                    auto blob = std::static_pointer_cast<arrow::BinaryArray>(array)->GetView(row);
                    values += "X'";
                    for (size_t i = 0; i < blob.size(); ++i) {
                        char hex[3];
                        snprintf(hex, sizeof(hex), "%02X", static_cast<unsigned char>(blob.data()[i]));
                        values += hex;
                    }
                    values += "'";
                } else if (array->type()->id() == arrow::Type::INT32) {
                    values += std::to_string(std::static_pointer_cast<arrow::Int32Array>(array)->Value(row));
                } else if (array->type()->id() == arrow::Type::INT64) {
                    values += std::to_string(std::static_pointer_cast<arrow::Int64Array>(array)->Value(row));
                } else if (array->type()->id() == arrow::Type::FLOAT) {
                    values += std::to_string(std::static_pointer_cast<arrow::FloatArray>(array)->Value(row));
                } else if (array->type()->id() == arrow::Type::DOUBLE) {
                    values += std::to_string(std::static_pointer_cast<arrow::DoubleArray>(array)->Value(row));
                } else {
                    values += quote_string(std::static_pointer_cast<arrow::StringArray>(array)->GetString(row));
                }
            }
            values += ")";
            std::string sql_str = prefix + values;
            if (session_->ExecuteSql(sql_str.c_str()) < 0) {
                last_error_ = std::string("INSERT failed: ") + session_->GetLastError();
                return -1;
            }
            ++rows_written_;
        }
        return 0;
    }
};

IBatchWriter* SqliteSession::CreateBatchWriter(const char* table) {
    return new SqliteBatchWriter(shared_from_this(), table);
}

// ==================== SqliteDriver 实现 ====================

std::shared_ptr<arrow::Schema> SqliteSession::InferSchema(IResultSet* result, std::string* error) {
    auto* rs = static_cast<SqliteResultSet*>(result);
    sqlite3_stmt* stmt = rs->GetStmt();
    int n = sqlite3_column_count(stmt);
    std::vector<std::shared_ptr<arrow::Field>> fields;
    for (int i = 0; i < n; ++i) {
        const char* name = sqlite3_column_name(stmt, i);
        const char* decl = sqlite3_column_decltype(stmt, i);
        std::shared_ptr<arrow::DataType> type = arrow::utf8();
        bool decimal = false;
        if (decl) {
            std::string t = decl;
            for (auto& c : t) c = static_cast<char>(toupper(c));
            if (t.find("INT") != std::string::npos)
                type = arrow::int64();
            else if (t.find("REAL") != std::string::npos || t.find("FLOAT") != std::string::npos ||
                     t.find("DOUBLE") != std::string::npos)
                type = arrow::float64();
            else if (t.find("NUMERIC") != std::string::npos || t.find("DECIMAL") != std::string::npos) {
                type = arrow::float64();
                decimal = true;
            } else if (t.find("BOOL") != std::string::npos)
                type = arrow::boolean();
            else if (t.find("BLOB") != std::string::npos)
                type = arrow::binary();
            else if (t.find("DATE") != std::string::npos || t.find("TIME") != std::string::npos)
                type = arrow::utf8();  // SQLite 无原生日期类型，以字符串存储
            // CHAR/VARCHAR/TEXT/CLOB 等均映射为 utf8（默认值）
        } else {
            // 无声明类型（如表达式列），根据运行时类型推断
            int runtime_type = sqlite3_column_type(stmt, i);
            if (runtime_type == SQLITE_INTEGER)
                type = arrow::int64();
            else if (runtime_type == SQLITE_FLOAT)
                type = arrow::float64();
            else if (runtime_type == SQLITE_BLOB)
                type = arrow::binary();
        }
        fields.push_back(arrow::field(name ? name : "", type, true,
                                      decimal ? arrow::key_value_metadata({"native_type"}, {"decimal"}) : nullptr));
    }
    return arrow::schema(fields);
}

SqliteDriver::~SqliteDriver() = default;

int SqliteDriver::Connect(const std::unordered_map<std::string, std::string>& params) {
    atomic_parameters = params;
    ConnectionPoolConfig config;
    config.max_connections = 10;
    config.min_connections = 0;
    config.idle_timeout = std::chrono::seconds(300);
    config.health_check_interval = std::chrono::seconds(60);

    auto it = params.find("path");
    db_path_ = (it != params.end()) ? it->second : ":memory:";

    bool readonly = (params.find("readonly") != params.end() && params.at("readonly") == "true");

    auto factory = [this, readonly](std::string* error) -> sqlite3* {
        sqlite3* db = nullptr;
        int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
        if (readonly) {
            flags = SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX;
        }

        int rc = sqlite3_open_v2(db_path_.c_str(), &db, flags, nullptr);
        if (rc != SQLITE_OK) {
            *error = db ? sqlite3_errmsg(db) : "sqlite3_open_v2 failed";
            if (db) sqlite3_close(db);
            return nullptr;
        }

        if (!readonly) sqlite3_exec(db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
        return db;
    };

    auto closer = [](sqlite3* db) {
        if (db) sqlite3_close(db);
    };
    auto pinger = [](sqlite3* db) -> bool {
        if (!db) return false;
        char* errmsg = nullptr;
        int rc = sqlite3_exec(db, "SELECT 1;", nullptr, nullptr, &errmsg);
        if (errmsg) sqlite3_free(errmsg);
        return rc == SQLITE_OK;
    };

    pool_ = std::make_unique<ConnectionPool<sqlite3*>>(config, factory, closer, pinger);
    LOG_INFO("SqliteDriver: initialized connection pool for %s", db_path_.c_str());
    return 0;
}

int SqliteDriver::Disconnect() {
    pool_.reset();
    LOG_INFO("SqliteDriver: disconnected");
    return 0;
}

bool SqliteDriver::Ping() { return pool_ != nullptr; }

std::shared_ptr<IDbSession> SqliteDriver::CreateSession() {
    if (!pool_) {
        last_error_ = "Driver not connected";
        return nullptr;
    }

    sqlite3* db = nullptr;
    std::string error;
    if (!pool_->Acquire(&db, &error)) {
        last_error_ = error;
        return nullptr;
    }

    return std::make_shared<SqliteSession>(this, db);
}

void SqliteDriver::ReturnToPool(sqlite3* db) {
    if (pool_ && db) {
        pool_->Return(db);
    }
}

int SqliteSession::BeginSnapshot(const DatabaseSnapshotOptions& options) {
    snapshot_timeout_ms_ = options.operation_timeout_ms;
    sqlite3_busy_timeout(conn_, snapshot_timeout_ms_);
    if (sqlite3_exec(conn_, "PRAGMA query_only=ON; BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK) {
        last_error_ = sqlite3_errmsg(conn_);
        sqlite3_exec(conn_, "PRAGMA query_only=OFF", nullptr, nullptr, nullptr);
        return -1;
    }
    snapshot_transaction_ = true;
    return 0;
}
void SqliteSession::CancelSnapshot() {
    snapshot_cancelled_ = true;
    sqlite3_interrupt(conn_);
}

int SqliteSession::Query(const char* sql, const DatabaseParameter* parameters, size_t parameter_count,
                         uint32_t max_rows, uint64_t max_bytes, ExplorationResult* output) {
    *output = {};
    last_error_.clear();
    if (snapshot_cancelled_) {
        last_error_ = "CANCELLED";
        return -1;
    }
    const std::string text(sql ? sql : "");
    const auto start = text.find_first_not_of(" \r\n\t");
    if (!snapshot_transaction_ || start == std::string::npos || text.compare(start, 7, "SELECT ") != 0) {
        last_error_ = "DATABASE_ERROR";
        return -1;
    }
    struct Progress {
        SqliteSession* self;
        std::chrono::steady_clock::time_point deadline;
        bool timeout = false;
    } progress{this, std::chrono::steady_clock::now() + std::chrono::milliseconds(snapshot_timeout_ms_)};
    sqlite3_progress_handler(
        conn_, 1000,
        [](void* context) {
            auto* p = static_cast<Progress*>(context);
            p->timeout = std::chrono::steady_clock::now() >= p->deadline;
            return p->timeout || p->self->snapshot_cancelled_ ? 1 : 0;
        },
        &progress);
    struct Clear {
        sqlite3* db;
        ~Clear() { sqlite3_progress_handler(db, 0, nullptr, nullptr); }
    } clear{conn_};
    sqlite3_stmt* raw = nullptr;
    const char* tail = nullptr;
    const int prepared = sqlite3_prepare_v2(conn_, sql, -1, &raw, &tail);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(raw, sqlite3_finalize);
    if (prepared != SQLITE_OK || !raw || !sqlite3_stmt_readonly(raw) ||
        (tail && std::string(tail).find_first_not_of(" \r\n\t") != std::string::npos) ||
        BindSqliteParameters(raw, parameters, parameter_count, &last_error_) != 0) {
        last_error_ = snapshot_cancelled_ ? "CANCELLED" : (progress.timeout ? "TIMEOUT" : "DATABASE_ERROR");
        return -1;
    }
    ExplorationResult result;
    for (int i = 0; i < sqlite3_column_count(raw); ++i) {
        const char* native = sqlite3_column_decltype(raw, i);
        result.columns.push_back({sqlite3_column_name(raw, i), native ? native : ""});
    }
    uint64_t bytes = 0;
    int status;
    while ((status = sqlite3_step(raw)) == SQLITE_ROW) {
        if (result.rows.size() >= max_rows) {
            last_error_ = "RESULT_LIMIT";
            return -1;
        }
        std::vector<ExplorationValue> row;
        for (int i = 0; i < sqlite3_column_count(raw); ++i) {
            const int type = sqlite3_column_type(raw, i);
            const auto length = (type == SQLITE_TEXT || type == SQLITE_BLOB) ? sqlite3_column_bytes(raw, i) : 0;
            bytes += 32 + length;
            if (bytes > max_bytes) {
                last_error_ = "RESULT_LIMIT";
                return -1;
            }
            if (type == SQLITE_NULL)
                row.emplace_back(std::monostate{});
            else if (type == SQLITE_INTEGER)
                row.emplace_back(int64_t(sqlite3_column_int64(raw, i)));
            else if (type == SQLITE_FLOAT)
                row.emplace_back(sqlite3_column_double(raw, i));
            else if (type == SQLITE_TEXT)
                row.emplace_back(std::string(reinterpret_cast<const char*>(sqlite3_column_text(raw, i)), length));
            else {
                const auto* data = static_cast<const uint8_t*>(sqlite3_column_blob(raw, i));
                row.emplace_back(length ? std::vector<uint8_t>(data, data + length) : std::vector<uint8_t>{});
            }
        }
        result.rows.push_back(std::move(row));
    }
    if (status != SQLITE_DONE || snapshot_cancelled_) {
        last_error_ = snapshot_cancelled_ ? "CANCELLED" : (progress.timeout ? "TIMEOUT" : "DATABASE_ERROR");
        return -1;
    }
    *output = std::move(result);
    return 0;
}
int SqliteSession::SnapshotPage(const char* sql, const DatabaseParameter* parameters, size_t count,
                                std::shared_ptr<arrow::Schema> expected, uint32_t max_rows, uint64_t max_bytes,
                                std::shared_ptr<arrow::RecordBatch>* output) {
    output->reset();
    last_error_.clear();
    if (snapshot_cancelled_) {
        last_error_ = "snapshot cancelled";
        return -1;
    }
    struct Progress {
        SqliteSession* self;
        std::chrono::steady_clock::time_point deadline;
    } progress{this, std::chrono::steady_clock::now() + std::chrono::milliseconds(snapshot_timeout_ms_)};
    sqlite3_progress_handler(
        conn_, 1000,
        [](void* p) {
            auto* v = static_cast<Progress*>(p);
            return v->self->snapshot_cancelled_ || std::chrono::steady_clock::now() >= v->deadline ? 1 : 0;
        },
        &progress);
    struct Clear {
        sqlite3* conn;
        ~Clear() { sqlite3_progress_handler(conn, 0, nullptr, nullptr); }
    } clear{conn_};
    sqlite3_stmt* raw = nullptr;
    const char* tail = nullptr;
    if (sqlite3_prepare_v2(conn_, sql, -1, &raw, &tail) != SQLITE_OK) {
        last_error_ = sqlite3_errmsg(conn_);
        return -1;
    }
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
    if (!raw || !sqlite3_stmt_readonly(raw) || (tail && *tail) || sqlite3_column_count(raw) != expected->num_fields()) {
        last_error_ = "invalid snapshot selection";
        return -1;
    }
    for (int i = 0; i < expected->num_fields(); ++i) {
        const char* physical = sqlite3_column_decltype(raw, i);
        if (expected->field(i)->name() != sqlite3_column_name(raw, i) || !physical ||
            !SnapshotPhysicalType("sqlite", physical, expected->field(i)->type()->id())) {
            last_error_ = "snapshot physical field mismatch: " + expected->field(i)->name();
            return -1;
        }
    }
    if (BindSqliteParameters(raw, parameters, count, &last_error_) != 0) return -1;
    SnapshotRows rows;
    uint64_t bytes = 0;
    int rc;
    while ((rc = sqlite3_step(raw)) == SQLITE_ROW) {
        if (rows.size() >= max_rows || snapshot_cancelled_) {
            last_error_ = "snapshot row limit/cancelled";
            return -1;
        }
        std::vector<SnapshotCell> row;
        for (int i = 0; i < expected->num_fields(); ++i) {
            auto length = sqlite3_column_bytes(raw, i);
            bytes += 16 + length;
            if (bytes > max_bytes) {
                last_error_ = "snapshot page byte budget exceeded";
                return -1;
            }
            if (sqlite3_column_type(raw, i) == SQLITE_NULL)
                row.push_back(std::nullopt);
            else
                row.emplace_back(std::string(reinterpret_cast<const char*>(sqlite3_column_text(raw, i)), length));
        }
        rows.push_back(std::move(row));
    }
    if (rc != SQLITE_DONE) {
        last_error_ = sqlite3_errmsg(conn_);
        return -1;
    }
    return MakeSnapshotBatch(expected, rows, max_bytes, output, &last_error_);
}

}  // namespace database
}  // namespace flowsql
