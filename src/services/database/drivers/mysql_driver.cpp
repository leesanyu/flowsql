// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "mysql_driver.h"
#include <sys/socket.h>
#include <array>
#include "../exploration_read.h"
#include "../metadata_deadline.h"

#include "../relation_adapters.h"

#include <arrow/api.h>
#include <arrow/io/memory.h>
#include <arrow/ipc/reader.h>
#include <arrow/ipc/writer.h>

#include <common/log.h>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>

namespace flowsql {
namespace database {

namespace {
class MetadataMysqlSession final : public MysqlSession {
 public:
    MetadataMysqlSession(MysqlDriver* driver, MYSQL* conn, int64_t deadline)
        : MysqlSession(driver, conn), budget_(conn->net.fd, deadline) {}
    ~MetadataMysqlSession() override { snapshot_cancelled_ = true; }
    void Cancel() override { CancelSnapshot(); }

 private:
    MetadataSocketDeadline budget_;
};
}  // namespace

// ==================== MysqlResultSet 实现 ====================

MysqlResultSet::MysqlResultSet(MYSQL_RES* result, std::function<void(MYSQL_RES*)> free_func)
    : result_(result), free_func_(free_func), has_next_(true), fetched_(false) {}

MysqlResultSet::~MysqlResultSet() {
    if (result_ && free_func_) {
        free_func_(result_);
    }
}

int MysqlResultSet::FieldCount() { return result_ ? mysql_num_fields(result_) : 0; }

const char* MysqlResultSet::FieldName(int index) const {
    if (!result_) return nullptr;
    MYSQL_FIELD* fields = mysql_fetch_fields(result_);
    return (index >= 0 && index < mysql_num_fields(result_)) ? fields[index].name : nullptr;
}

int MysqlResultSet::FieldType(int index) const {
    if (!result_) return 0;
    MYSQL_FIELD* fields = mysql_fetch_fields(result_);
    return (index >= 0 && index < mysql_num_fields(result_)) ? fields[index].type : 0;
}

int MysqlResultSet::FieldLength(int index) {
    if (!result_) return 0;
    MYSQL_FIELD* fields = mysql_fetch_fields(result_);
    return (index >= 0 && index < mysql_num_fields(result_)) ? fields[index].length : 0;
}

bool MysqlResultSet::HasNext() { return has_next_; }

bool MysqlResultSet::Next() {
    if (!result_ || !has_next_) return false;

    MYSQL_ROW row = mysql_fetch_row(result_);
    if (!row) {
        has_next_ = false;
        fetched_ = false;
        return false;
    }

    current_row_ = row;
    fetched_ = true;
    return true;
}

int MysqlResultSet::GetInt(int index, int* value) {
    if (!current_row_ || !fetched_) return -1;
    if (index < 0 || index >= mysql_num_fields(result_)) return -1;
    if (!current_row_[index]) return -1;
    char* end = nullptr;
    errno = 0;
    long v = std::strtol(current_row_[index], &end, 10);
    if (errno != 0 || end == current_row_[index] || v < INT_MIN || v > INT_MAX) return -1;
    *value = static_cast<int>(v);
    return 0;
}

int MysqlResultSet::GetInt64(int index, int64_t* value) {
    if (!current_row_ || !fetched_) return -1;
    if (index < 0 || index >= mysql_num_fields(result_)) return -1;
    if (!current_row_[index]) return -1;
    char* end = nullptr;
    errno = 0;
    long long v = std::strtoll(current_row_[index], &end, 10);
    if (errno != 0 || end == current_row_[index]) return -1;
    *value = static_cast<int64_t>(v);
    return 0;
}

int MysqlResultSet::GetDouble(int index, double* value) {
    if (!current_row_ || !fetched_) return -1;
    if (index < 0 || index >= mysql_num_fields(result_)) return -1;
    if (!current_row_[index]) return -1;
    char* end = nullptr;
    errno = 0;
    double v = std::strtod(current_row_[index], &end);
    if (errno != 0 || end == current_row_[index]) return -1;
    *value = v;
    return 0;
}

int MysqlResultSet::GetString(int index, const char** val, size_t* len) {
    if (!current_row_ || !fetched_) return -1;
    if (index < 0 || index >= mysql_num_fields(result_)) return -1;
    if (!current_row_[index]) return -1;
    *val = current_row_[index];
    if (len) {
        unsigned long* lengths = mysql_fetch_lengths(result_);
        *len = lengths ? lengths[index] : strlen(current_row_[index]);
    }
    return 0;
}

bool MysqlResultSet::IsNull(int index) {
    if (!current_row_ || !fetched_) return true;
    if (index < 0 || index >= mysql_num_fields(result_)) return true;
    return current_row_[index] == nullptr;
}

// ==================== MysqlSession 实现 ====================

MysqlSession::MysqlSession(MysqlDriver* driver, MYSQL* conn) : RelationDbSessionBase<MysqlTraits>(driver, conn) {}

MysqlSession::~MysqlSession() {
    if (conn_) {
        if (snapshot_cancelled_) {
            static_cast<MysqlDriver*>(driver_)->DiscardSnapshot(conn_);
            conn_ = nullptr;
            return;
        }
        if (snapshot_transaction_) {
            if (mysql_query(conn_, "ROLLBACK") != 0) {
                static_cast<MysqlDriver*>(driver_)->DiscardSnapshot(conn_);
                conn_ = nullptr;
                return;
            }
            timeval timeout{};
            setsockopt(conn_->net.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        }
        ReturnConnection(conn_);
        conn_ = nullptr;
    }
}

MYSQL_STMT* MysqlSession::PrepareStatement(MYSQL* conn, const char* sql, std::string* error) {
    if (!conn) {
        *error = "null connection";
        return nullptr;
    }

    MYSQL_STMT* stmt = mysql_stmt_init(conn);
    if (!stmt) {
        *error = "mysql_stmt_init failed: " + std::string(mysql_error(conn));
        return nullptr;
    }

    if (mysql_stmt_prepare(stmt, sql, strlen(sql)) != 0) {
        *error = "mysql_stmt_prepare failed: " + std::string(mysql_stmt_error(stmt));
        mysql_stmt_close(stmt);
        return nullptr;
    }

    return stmt;
}

int MysqlSession::ExecuteStatement(MYSQL_STMT* stmt, std::string* error) {
    if (!stmt) {
        *error = "null statement";
        return -1;
    }

    if (mysql_stmt_execute(stmt) != 0) {
        *error = "mysql_stmt_execute failed: " + std::string(mysql_stmt_error(stmt));
        return -1;
    }

    return 0;
}

MYSQL_RES* MysqlSession::GetResultMetadata(MYSQL_STMT* stmt, std::string* error) {
    (void)error;
    if (!stmt) return nullptr;

    MYSQL_RES* metadata = mysql_stmt_result_metadata(stmt);
    if (!metadata) {
        return nullptr;
    }

    return metadata;
}

int MysqlSession::GetAffectedRows(MYSQL_STMT* stmt) {
    if (!stmt) return 0;
    return static_cast<int>(mysql_stmt_affected_rows(stmt));
}

std::string MysqlSession::GetDriverError(MYSQL* conn) {
    if (!conn) return "null connection";
    return mysql_error(conn);
}

void MysqlSession::FreeResult(MYSQL_RES* result) {
    if (result) {
        mysql_free_result(result);
    }
}

void MysqlSession::FreeStatement(MYSQL_STMT* stmt) {
    if (stmt) {
        mysql_stmt_close(stmt);
    }
}

bool MysqlSession::PingImpl(MYSQL* conn) {
    if (!conn) return false;
    return mysql_ping(conn) == 0;
}

void MysqlSession::ReturnConnection(MYSQL* conn) {
    auto* mysql_driver = static_cast<MysqlDriver*>(this->driver_);
    if (mysql_driver) {
        mysql_driver->ReturnToPool(conn);
    }
}

IResultSet* MysqlSession::CreateResultSet(MYSQL_RES* result, std::function<void(MYSQL_RES*)> free_func) {
    return new MysqlResultSet(result, free_func);
}

// 使用简单 API 执行查询（覆盖基类的 prepared statement 路径）
// 设计说明：MySQL 的简单 API（mysql_query）对于动态 SQL 已足够，
// 且避免了 prepared statement 的额外往返开销。
// 写入路径（InsertBatch）通过 ExecuteSql 同样走简单 API，保持一致。
int MysqlSession::ExecuteQuery(const char* sql, IResultSet** result) {
    last_error_.clear();
    if (mysql_query(conn_, sql) != 0) {
        last_error_ = mysql_error(conn_);
        return -1;
    }
    MYSQL_RES* res = mysql_store_result(conn_);
    if (!res) {
        last_error_ = mysql_error(conn_);
        return -1;
    }
    *result = new MysqlResultSet(res, [](MYSQL_RES* r) { mysql_free_result(r); });
    return 0;
}

int MysqlSession::ExecuteSql(const char* sql) {
    last_error_.clear();
    if (mysql_query(conn_, sql) != 0) {
        last_error_ = mysql_error(conn_);
        return -1;
    }
    return static_cast<int>(mysql_affected_rows(conn_));
}

namespace {

int BindMysqlParameters(MYSQL_STMT* statement, const DatabaseParameter* parameters, size_t parameter_count,
                        std::string* error) {
    if (mysql_stmt_param_count(statement) != parameter_count ||
        parameter_count > static_cast<size_t>(std::numeric_limits<unsigned int>::max())) {
        *error = "prepared command parameter count mismatch";
        return -1;
    }
    std::vector<MYSQL_BIND> bindings(parameter_count);
    auto nulls = std::make_unique<bool[]>(parameter_count);
    std::vector<unsigned long> lengths(parameter_count);
    for (size_t index = 0; index < parameter_count; ++index) {
        auto& binding = bindings[index];
        std::memset(&binding, 0, sizeof(binding));
        nulls[index] = 0;
        binding.is_null = &nulls[index];
        const auto& parameter = parameters[index];
        switch (parameter.kind) {
            case DatabaseParameterKind::kNull:
                binding.buffer_type = MYSQL_TYPE_NULL;
                nulls[index] = 1;
                break;
            case DatabaseParameterKind::kInt64:
                binding.buffer_type = MYSQL_TYPE_LONGLONG;
                binding.buffer = const_cast<int64_t*>(&parameter.int64_value);
                binding.buffer_length = sizeof(parameter.int64_value);
                break;
            case DatabaseParameterKind::kUInt64:
                binding.buffer_type = MYSQL_TYPE_LONGLONG;
                binding.buffer = const_cast<uint64_t*>(&parameter.uint64_value);
                binding.buffer_length = sizeof(parameter.uint64_value);
                binding.is_unsigned = 1;
                break;
            case DatabaseParameterKind::kDouble:
                binding.buffer_type = MYSQL_TYPE_DOUBLE;
                binding.buffer = const_cast<double*>(&parameter.double_value);
                binding.buffer_length = sizeof(parameter.double_value);
                break;
            case DatabaseParameterKind::kString:
            case DatabaseParameterKind::kBlob:
                if ((!parameter.data && parameter.size != 0) ||
                    parameter.size > static_cast<size_t>(std::numeric_limits<unsigned long>::max())) {
                    *error = "prepared command value exceeds MySQL limit";
                    return -1;
                }
                lengths[index] = static_cast<unsigned long>(parameter.size);
                binding.buffer_type =
                    parameter.kind == DatabaseParameterKind::kString ? MYSQL_TYPE_STRING : MYSQL_TYPE_BLOB;
                binding.buffer = const_cast<void*>(parameter.data);
                binding.buffer_length = lengths[index];
                binding.length = &lengths[index];
                break;
        }
    }
    if (parameter_count != 0 && mysql_stmt_bind_param(statement, bindings.data()) != 0) {
        *error = mysql_stmt_error(statement);
        return -1;
    }
    if (mysql_stmt_execute(statement) != 0) {
        *error = mysql_stmt_error(statement);
        return -1;
    }
    const auto changed = mysql_stmt_affected_rows(statement);
    return changed > static_cast<my_ulonglong>(std::numeric_limits<int>::max()) ? std::numeric_limits<int>::max()
                                                                                : static_cast<int>(changed);
}

}  // namespace

int MysqlSession::ExecutePrepared(const char* sql, const DatabaseParameter* parameters, size_t parameter_count) {
    last_error_.clear();
    if (!sql || (parameter_count != 0 && !parameters)) {
        last_error_ = "invalid prepared command";
        return -1;
    }
    MYSQL_STMT* statement = PrepareStatement(conn_, sql, &last_error_);
    if (!statement) return -1;
    const int result = BindMysqlParameters(statement, parameters, parameter_count, &last_error_);
    mysql_stmt_close(statement);
    return result;
}

int MysqlSession::ExecutePreparedBatch(const char* sql, const DatabaseParameter* parameters,
                                       size_t parameters_per_execution, size_t execution_count) {
    last_error_.clear();
    if (!sql || (execution_count != 0 && (!parameters || parameters_per_execution == 0)) ||
        (execution_count != 0 && parameters_per_execution > std::numeric_limits<size_t>::max() / execution_count)) {
        last_error_ = "invalid prepared batch";
        return -1;
    }
    if (execution_count == 0) return 0;
    if (BeginTransaction() != 0) return -1;
    MYSQL_STMT* statement = PrepareStatement(conn_, sql, &last_error_);
    if (!statement) {
        const std::string failure = last_error_;
        RollbackTransaction();
        last_error_ = failure;
        return -1;
    }
    int64_t changed = 0;
    for (size_t execution = 0; execution < execution_count; ++execution) {
        const int result = BindMysqlParameters(statement, parameters + execution * parameters_per_execution,
                                               parameters_per_execution, &last_error_);
        if (result < 0 || mysql_stmt_reset(statement) != 0) {
            if (result >= 0) last_error_ = mysql_stmt_error(statement);
            mysql_stmt_close(statement);
            const std::string failure = last_error_;
            RollbackTransaction();
            last_error_ = failure;
            return -1;
        }
        changed += result;
    }
    mysql_stmt_close(statement);
    if (CommitTransaction() != 0) {
        const std::string failure = last_error_;
        RollbackTransaction();
        last_error_ = failure;
        return -1;
    }
    return changed > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max() : static_cast<int>(changed);
}

std::shared_ptr<arrow::Schema> MysqlSession::InferSchema(IResultSet* result, std::string* error) {
    auto* rs = static_cast<MysqlResultSet*>(result);
    MYSQL_RES* mysql_res = rs->GetResult();
    int n = mysql_num_fields(mysql_res);
    MYSQL_FIELD* fields = mysql_fetch_fields(mysql_res);
    std::vector<std::shared_ptr<arrow::Field>> arrow_fields;
    for (int i = 0; i < n; ++i) {
        std::shared_ptr<arrow::DataType> type;
        const bool is_unsigned = (fields[i].flags & UNSIGNED_FLAG) != 0;
        switch (fields[i].type) {
            case MYSQL_TYPE_TINY:
                if (!is_unsigned && fields[i].length == 1)
                    type = arrow::boolean();
                else
                    type = is_unsigned ? arrow::uint8() : arrow::int8();
                break;
            case MYSQL_TYPE_SHORT:
                type = is_unsigned ? arrow::uint16() : arrow::int16();
                break;
            case MYSQL_TYPE_LONG:
            case MYSQL_TYPE_INT24:
                type = is_unsigned ? arrow::uint32() : arrow::int32();
                break;
            case MYSQL_TYPE_LONGLONG:
                type = is_unsigned ? arrow::uint64() : arrow::int64();
                break;
            case MYSQL_TYPE_FLOAT:
                type = arrow::float32();
                break;
            case MYSQL_TYPE_DOUBLE:
            case MYSQL_TYPE_DECIMAL:
            case MYSQL_TYPE_NEWDECIMAL:
                type = arrow::float64();
                break;
            case MYSQL_TYPE_BLOB:
            case MYSQL_TYPE_TINY_BLOB:
            case MYSQL_TYPE_MEDIUM_BLOB:
            case MYSQL_TYPE_LONG_BLOB:
                type = arrow::binary();
                break;
            default:
                type = arrow::utf8();
                break;
        }
        const bool decimal = fields[i].type == MYSQL_TYPE_DECIMAL || fields[i].type == MYSQL_TYPE_NEWDECIMAL;
        arrow_fields.push_back(
            arrow::field(fields[i].name, type, (fields[i].flags & NOT_NULL_FLAG) == 0,
                         decimal ? arrow::key_value_metadata({"native_type"}, {"decimal"}) : nullptr));
    }
    return arrow::schema(arrow_fields);
}

IBatchReader* MysqlSession::CreateBatchReader(IResultSet* result, std::shared_ptr<arrow::Schema> schema) {
    return new RelationBatchReader(shared_from_this(), result, schema);
}

// ==================== MysqlBatchWriter 实现 ====================

class MysqlBatchWriter : public RelationBatchWriterBase {
 public:
    MysqlBatchWriter(std::shared_ptr<IDbSession> session, const char* table)
        : RelationBatchWriterBase(std::move(session), table) {}

 protected:
    // MySQL 用反引号包裹标识符，内部反引号用 `` 转义
    std::string QuoteIdentifier(const std::string& name) override {
        std::string result = "`";
        for (char c : name) {
            if (c == '`')
                result += "``";
            else
                result += c;
        }
        result += "`";
        return result;
    }

    int CreateTable(std::shared_ptr<arrow::Schema> schema) override {
        std::string ddl = "CREATE TABLE IF NOT EXISTS " + QuoteIdentifier(table_) + " (";
        for (int i = 0; i < schema->num_fields(); ++i) {
            if (i > 0) ddl += ", ";
            ddl += QuoteIdentifier(schema->field(i)->name()) + " ";
            auto type_id = schema->field(i)->type()->id();
            if (type_id == arrow::Type::INT32)
                ddl += "INT";
            else if (type_id == arrow::Type::INT64)
                ddl += "BIGINT";
            else if (type_id == arrow::Type::FLOAT)
                ddl += "FLOAT";
            else if (type_id == arrow::Type::DOUBLE)
                ddl += "DOUBLE";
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

    /* MySQL 分块多值 INSERT（每次最多 1000 行，性能优化）
       字符串转义：' → \'，\ → \\
    */
    int InsertBatch(std::shared_ptr<arrow::RecordBatch> batch) override {
        if (batch->num_rows() == 0) return 0;

        auto quote_string = [](const std::string& s) -> std::string {
            std::string r = "'";
            for (char c : s) {
                if (c == '\'')
                    r += "\\'";
                else if (c == '\\')
                    r += "\\\\";
                else
                    r += c;
            }
            r += "'";
            return r;
        };

        const int64_t chunk_size = 1000;
        std::string prefix = "INSERT INTO " + QuoteIdentifier(table_) + " VALUES ";

        for (int64_t start = 0; start < batch->num_rows(); start += chunk_size) {
            int64_t end = std::min(start + chunk_size, batch->num_rows());
            std::string sql = prefix;
            for (int64_t row = start; row < end; ++row) {
                if (row > start) sql += ", ";
                sql += BuildRowValues(batch, row, quote_string);
            }
            if (session_->ExecuteSql(sql.c_str()) < 0) {
                last_error_ = std::string("INSERT failed: ") + session_->GetLastError();
                return -1;
            }
            rows_written_ += (end - start);
        }
        return 0;
    }
};

IBatchWriter* MysqlSession::CreateBatchWriter(const char* table) {
    return new MysqlBatchWriter(shared_from_this(), table);
}

// ==================== MysqlDriver 实现 ====================

MysqlDriver::~MysqlDriver() = default;

int MysqlDriver::Connect(const std::unordered_map<std::string, std::string>& params) {
    atomic_parameters = params;
    ConnectionPoolConfig config;
    config.max_connections = 10;
    config.min_connections = 0;
    config.idle_timeout = std::chrono::seconds(300);
    config.health_check_interval = std::chrono::seconds(60);

    auto it = params.find("host");
    host_ = (it != params.end()) ? it->second : "localhost";

    it = params.find("port");
    if (it != params.end()) port_ = std::stoi(it->second);

    it = params.find("user");
    user_ = (it != params.end()) ? it->second : "root";

    it = params.find("password");
    password_ = (it != params.end()) ? it->second : "";

    it = params.find("database");
    database_ = (it != params.end()) ? it->second : "";

    it = params.find("charset");
    if (it != params.end()) charset_ = it->second;

    it = params.find("timeout");
    if (it != params.end()) timeout_ = std::stoi(it->second);

    const auto deadline = params.count("_dataset_deadline_ms") ? std::stoll(params.at("_dataset_deadline_ms")) : 0;
    auto factory = [this, deadline](std::string* error) -> MYSQL* {
        MYSQL* conn = mysql_init(nullptr);
        if (!conn) {
            *error = "mysql_init failed";
            return nullptr;
        }
        mysql_options(conn, MYSQL_OPT_CONNECT_TIMEOUT, &timeout_);
        mysql_options(conn, MYSQL_SET_CHARSET_NAME, charset_.c_str());
        if (deadline) {
            net_async_status status = NET_ASYNC_NOT_READY;
            while (MetadataIoNow() < deadline) {
                status = mysql_real_connect_nonblocking(conn, host_.c_str(), user_.c_str(), password_.c_str(),
                                                        database_.c_str(), port_, nullptr, 0);
                if (status != NET_ASYNC_NOT_READY) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (status == NET_ASYNC_COMPLETE && MetadataIoNow() < deadline) return conn;
            *error = "metadata connection unavailable";
            mysql_close(conn);
            return nullptr;
        }
        if (!mysql_real_connect(conn, host_.c_str(), user_.c_str(), password_.c_str(), database_.c_str(), port_,
                                nullptr, 0)) {
            *error = mysql_error(conn);
            mysql_close(conn);
            return nullptr;
        }
        return conn;
    };

    auto closer = [](MYSQL* conn) {
        if (conn) mysql_close(conn);
    };
    auto pinger = [](MYSQL* conn) -> bool { return conn && mysql_ping(conn) == 0; };

    pool_ = std::make_unique<ConnectionPool<MYSQL*>>(config, factory, closer, pinger);

    // 探测连接：验证凭据有效，避免 Connect() 对错误密码返回 0
    MYSQL* probe = nullptr;
    std::string probe_error;
    if (!pool_->Acquire(&probe, &probe_error)) {
        last_error_ = probe_error;
        pool_.reset();
        return -1;
    }
    pool_->Return(probe);

    LOG_INFO("MysqlDriver: initialized connection pool for %s:%d/%s", host_.c_str(), port_, database_.c_str());
    return 0;
}

int MysqlDriver::Disconnect() {
    pool_.reset();
    LOG_INFO("MysqlDriver: disconnected");
    return 0;
}

bool MysqlDriver::Ping() { return pool_ != nullptr; }

std::shared_ptr<IDbSession> MysqlDriver::CreateSession() {
    if (!pool_) {
        last_error_ = "Driver not connected";
        return nullptr;
    }

    MYSQL* conn = nullptr;
    std::string error;
    if (!pool_->Acquire(&conn, &error)) {
        last_error_ = error;
        return nullptr;
    }

    if (atomic_parameters.count("_dataset_deadline_ms"))
        return std::make_shared<MetadataMysqlSession>(this, conn,
                                                      std::stoll(atomic_parameters.at("_dataset_deadline_ms")));
    return std::make_shared<MysqlSession>(this, conn);
}

void MysqlDriver::ReturnToPool(MYSQL* conn) {
    if (pool_ && conn) {
        pool_->Return(conn);
    }
}

void MysqlDriver::DiscardSnapshot(MYSQL* conn) {
    if (pool_) pool_->Discard(conn);
}
int MysqlSession::BeginSnapshot(const DatabaseSnapshotOptions& options) {
    snapshot_timeout_ms_ = options.operation_timeout_ms;
    snapshot_socket_ = conn_->net.fd;
    timeval timeout{static_cast<long>(snapshot_timeout_ms_ / 1000),
                    static_cast<long>((snapshot_timeout_ms_ % 1000) * 1000)};
    setsockopt(snapshot_socket_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    if (ExecuteSql("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ") < 0 ||
        ExecuteSql("START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY") < 0)
        return -1;
    snapshot_transaction_ = true;
    return 0;
}
void MysqlSession::CancelSnapshot() {
    snapshot_cancelled_ = true;
    const int socket = snapshot_socket_.load();
    if (socket >= 0) shutdown(socket, SHUT_RDWR);
}
int MysqlSession::SnapshotPage(const char* sql, const DatabaseParameter* parameters, size_t count,
                               std::shared_ptr<arrow::Schema> expected, uint32_t max_rows, uint64_t max_bytes,
                               std::shared_ptr<arrow::RecordBatch>* output) {
    output->reset();
    last_error_.clear();
    if (snapshot_cancelled_) {
        last_error_ = "snapshot cancelled";
        return -1;
    }
    std::string bounded = sql;
    bounded.insert(6, " /*+ MAX_EXECUTION_TIME(" + std::to_string(snapshot_timeout_ms_) + ") */");
    MYSQL_STMT* raw = PrepareStatement(conn_, bounded.c_str(), &last_error_);
    if (!raw) return -1;
    std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)> stmt(raw, mysql_stmt_close);
    if (BindMysqlParameters(raw, parameters, count, &last_error_) < 0) return -1;
    std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> meta(mysql_stmt_result_metadata(raw), mysql_free_result);
    if (!meta || mysql_num_fields(meta.get()) != static_cast<unsigned>(expected->num_fields())) {
        last_error_ = "snapshot metadata mismatch";
        return -1;
    }
    MYSQL_FIELD* fields = mysql_fetch_fields(meta.get());
    auto physical = [](const MYSQL_FIELD& f) -> std::string {
        switch (f.type) {
            case MYSQL_TYPE_TINY:
            case MYSQL_TYPE_SHORT:
            case MYSQL_TYPE_LONG:
            case MYSQL_TYPE_LONGLONG:
            case MYSQL_TYPE_INT24:
                return f.flags & UNSIGNED_FLAG ? "int unsigned" : "int";
            case MYSQL_TYPE_FLOAT:
            case MYSQL_TYPE_DOUBLE:
                return "double";
            case MYSQL_TYPE_DECIMAL:
            case MYSQL_TYPE_NEWDECIMAL:
                return "decimal";
            case MYSQL_TYPE_STRING:
            case MYSQL_TYPE_VAR_STRING:
            case MYSQL_TYPE_VARCHAR:
            case MYSQL_TYPE_BLOB:
            case MYSQL_TYPE_TINY_BLOB:
            case MYSQL_TYPE_MEDIUM_BLOB:
            case MYSQL_TYPE_LONG_BLOB:
                return "text";
            default:
                return "unsupported";
        }
    };
    const int n = expected->num_fields();
    std::vector<MYSQL_BIND> bindings(n);
    std::vector<unsigned long> lengths(n);
    std::vector<std::array<char, 128>> scratch(n);
    auto nulls = std::make_unique<bool[]>(n);
    auto truncated = std::make_unique<bool[]>(n);
    for (int i = 0; i < n; ++i) {
        if (expected->field(i)->name() != fields[i].name ||
            !SnapshotPhysicalType("mysql", physical(fields[i]), expected->field(i)->type()->id())) {
            last_error_ = "snapshot physical field mismatch: " + expected->field(i)->name();
            return -1;
        }
        auto& b = bindings[i];
        std::memset(&b, 0, sizeof(b));
        b.buffer_type = MYSQL_TYPE_STRING;
        b.length = &lengths[i];
        b.is_null = &nulls[i];
        b.error = &truncated[i];
        b.buffer = scratch[i].data();
        b.buffer_length = scratch[i].size();
    }
    if (mysql_stmt_bind_result(raw, bindings.data())) {
        last_error_ = mysql_stmt_error(raw);
        return -1;
    }
    SnapshotRows rows;
    uint64_t bytes = 0;
    int rc;
    while ((rc = mysql_stmt_fetch(raw)) == 0 || rc == MYSQL_DATA_TRUNCATED) {
        if (rows.size() >= max_rows || snapshot_cancelled_) {
            last_error_ = "snapshot row limit/cancelled";
            return -1;
        }
        std::vector<SnapshotCell> row;
        for (int i = 0; i < n; ++i) {
            bytes += 16 + (nulls[i] ? 0 : lengths[i]);
            if (bytes > max_bytes) {
                last_error_ = "snapshot page byte budget exceeded";
                return -1;
            }
            if (nulls[i]) {
                row.push_back(std::nullopt);
                continue;
            }
            std::string value(lengths[i], '\0');
            MYSQL_BIND b{};
            b.buffer_type = MYSQL_TYPE_STRING;
            b.buffer = value.data();
            b.buffer_length = value.size();
            if (mysql_stmt_fetch_column(raw, &b, i, 0)) {
                last_error_ = mysql_stmt_error(raw);
                return -1;
            }
            row.emplace_back(std::move(value));
        }
        rows.push_back(std::move(row));
    }
    if (rc != MYSQL_NO_DATA) {
        last_error_ = mysql_stmt_error(raw);
        return -1;
    }
    return MakeSnapshotBatch(expected, rows, max_bytes, output, &last_error_);
}

void MysqlDriver::CancelExploration(unsigned long thread_id) {
    MYSQL* control = mysql_init(nullptr);
    if (!control) return;
    unsigned int timeout = 1;
    mysql_options(control, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
    mysql_options(control, MYSQL_OPT_READ_TIMEOUT, &timeout);
    if (mysql_real_connect(control, host_.c_str(), user_.c_str(), password_.c_str(), database_.c_str(), port_, nullptr,
                           0))
        mysql_query(control, ("KILL QUERY " + std::to_string(thread_id)).c_str());
    mysql_close(control);
}
void MysqlSession::Cancel() {
    if (snapshot_cancelled_.exchange(true)) return;
    static_cast<MysqlDriver*>(driver_)->CancelExploration(mysql_thread_id(conn_));
    const int socket = snapshot_socket_.load();
    if (socket >= 0) shutdown(socket, SHUT_RDWR);
}
int MysqlSession::Query(const char* sql, const DatabaseParameter* parameters, size_t count, uint32_t max_rows,
                        uint64_t max_bytes, ExplorationResult* output) {
    const auto started = std::chrono::steady_clock::now();
    auto failure = [&](unsigned code) {
        const bool timeout =
            code == 3024 || code == 1317 ||
            std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(snapshot_timeout_ms_);
        const bool cancelled = snapshot_cancelled_;
        if (timeout && !cancelled) Cancel();
        last_error_ = cancelled ? "CANCELLED" : timeout ? "TIMEOUT" : "DATABASE_ERROR";
        return -1;
    };
    *output = {};
    last_error_.clear();
    if (snapshot_cancelled_) {
        last_error_ = "CANCELLED";
        return -1;
    }
    if (!snapshot_transaction_ || !ExplorationSelect(sql, "mysql") || !max_rows || !max_bytes) {
        last_error_ = "READ_ONLY";
        return -1;
    }
    std::string bounded = sql;
    bounded.insert(bounded.find_first_not_of(" \r\n\t") + 6,
                   " /*+ MAX_EXECUTION_TIME(" + std::to_string(snapshot_timeout_ms_) + ") */");
    MYSQL_STMT* raw = PrepareStatement(conn_, bounded.c_str(), &last_error_);
    if (!raw) return -1;
    std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)> statement(raw, mysql_stmt_close);
    if (BindMysqlParameters(raw, parameters, count, &last_error_) < 0) {
        return failure(mysql_stmt_errno(raw));
    }
    std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> metadata(mysql_stmt_result_metadata(raw),
                                                                      mysql_free_result);
    if (!metadata) {
        last_error_ = "DATABASE_ERROR";
        return -1;
    }
    const auto n = mysql_num_fields(metadata.get());
    const auto* fields = mysql_fetch_fields(metadata.get());
    ExplorationResult result;
    std::vector<std::string> types;
    for (unsigned i = 0; i < n; ++i) {
        std::string type = "text";
        switch (fields[i].type) {
            case MYSQL_TYPE_TINY:
            case MYSQL_TYPE_SHORT:
            case MYSQL_TYPE_INT24:
            case MYSQL_TYPE_LONG:
            case MYSQL_TYPE_LONGLONG:
                type = "integer";
                break;
            case MYSQL_TYPE_FLOAT:
            case MYSQL_TYPE_DOUBLE:
                type = "number";
                break;
            case MYSQL_TYPE_DATE:
            case MYSQL_TYPE_DATETIME:
            case MYSQL_TYPE_TIMESTAMP:
            case MYSQL_TYPE_TIME:
            case MYSQL_TYPE_YEAR:
                type = "text";
                break;
            case MYSQL_TYPE_DECIMAL:
            case MYSQL_TYPE_NEWDECIMAL:
                type = "decimal";
                break;
            default:
                if (fields[i].charsetnr == 63) type = "binary";
                break;
        }
        types.push_back(type);
        result.columns.push_back({fields[i].name, type});
    }
    std::vector<MYSQL_BIND> bindings(n);
    std::vector<unsigned long> lengths(n);
    std::vector<std::array<char, 128>> scratch(n);
    auto nulls = std::make_unique<bool[]>(n);
    auto truncated = std::make_unique<bool[]>(n);
    for (unsigned i = 0; i < n; ++i) {
        bindings[i] = {};
        bindings[i].buffer_type = MYSQL_TYPE_STRING;
        bindings[i].buffer = scratch[i].data();
        bindings[i].buffer_length = scratch[i].size();
        bindings[i].length = &lengths[i];
        bindings[i].is_null = &nulls[i];
        bindings[i].error = &truncated[i];
    }
    if (mysql_stmt_bind_result(raw, bindings.data())) {
        last_error_ = "DATABASE_ERROR";
        return -1;
    }
    uint64_t bytes = 0;
    int rc;
    while ((rc = mysql_stmt_fetch(raw)) == 0 || rc == MYSQL_DATA_TRUNCATED) {
        if (snapshot_cancelled_ || result.rows.size() >= max_rows) {
            last_error_ = snapshot_cancelled_ ? "CANCELLED" : "RESULT_LIMIT";
            return -1;
        }
        std::vector<ExplorationValue> row;
        for (unsigned i = 0; i < n; ++i) {
            bytes += 16 + (nulls[i] ? 0 : lengths[i]);
            if (bytes > max_bytes) {
                last_error_ = "RESULT_LIMIT";
                return -1;
            }
            if (nulls[i]) {
                row.emplace_back(std::monostate{});
                continue;
            }
            std::string text(lengths[i], '\0');
            MYSQL_BIND binding{};
            binding.buffer_type = MYSQL_TYPE_STRING;
            binding.buffer = text.data();
            binding.buffer_length = text.size();
            if (mysql_stmt_fetch_column(raw, &binding, i, 0)) {
                last_error_ = "DATABASE_ERROR";
                return -1;
            }
            try {
                row.push_back(ExplorationText(text, types[i]));
            } catch (...) {
                last_error_ = "UNSUPPORTED_TYPE";
                return -1;
            }
        }
        result.rows.push_back(std::move(row));
    }
    if (rc != MYSQL_NO_DATA) {
        return failure(mysql_stmt_errno(raw));
    }
    if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(snapshot_timeout_ms_))
        return failure(3024);
    *output = std::move(result);
    return 0;
}

}  // namespace database
}  // namespace flowsql
