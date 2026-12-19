// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "clickhouse_driver.h"
#include <rapidjson/document.h>
#include <unistd.h>
#include <common/metadata_http.hpp>
#include "../exploration_read.h"
#include "../managed_query_schema.h"

#include <arrow/api.h>
#include <arrow/io/memory.h>
#include <arrow/ipc/reader.h>
#include <arrow/ipc/writer.h>
#include <httplib.h>

#include <common/log.h>

#include <cerrno>
#include <iomanip>
#include <limits>
#include <mutex>
#include <sstream>

namespace flowsql {
namespace database {

struct ClickHouseWriteTransport {
    ClickHouseWriteTransport(const std::string& host, int port) : client(host, port) {
        client.set_connection_timeout(10);
        client.set_read_timeout(60);
        client.set_write_timeout(60);
        client.set_keep_alive(true);
        client.set_tcp_nodelay(true);
    }
    httplib::Client client;
    std::mutex mutex;
};

// 表名转义：将反引号替换为双反引号，防止 SQL 注入（与 MySQL 驱动保持一致）
static std::string QuoteIdentifier(const std::string& name) {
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

// ==================== ClickHouseDriver 实现 ====================

int ClickHouseDriver::Connect(const std::unordered_map<std::string, std::string>& params) {
    metadata_deadline_ = params.count("_dataset_deadline_ms") ? std::stoll(params.at("_dataset_deadline_ms")) : 0;
    auto get = [&](const std::string& k, const std::string& def) {
        auto it = params.find(k);
        return it != params.end() ? it->second : def;
    };
    host_ = get("host", "127.0.0.1");
    port_ = std::stoi(get("port", "8123"));
    user_ = get("user", "default");
    password_ = get("password", "");
    database_ = get("database", "default");

    // Ping 返回具体错误（区分网络不可达 vs 认证失败）
    if (!Ping()) {
        // last_error_ 已在 Ping() 内部根据 HTTP 状态码设置
        return -1;
    }
    connected_ = true;
    write_transport_ = std::make_shared<ClickHouseWriteTransport>(host_, port_);
    LOG_INFO("ClickHouseDriver: connected to %s:%d/%s", host_.c_str(), port_, database_.c_str());
    return 0;
}

bool ClickHouseDriver::Ping() {
    httplib::Client client(host_, port_);
    client.set_connection_timeout(5);
    MetadataHttpBudget budget(client, metadata_deadline_);
    httplib::Headers headers = {{"X-ClickHouse-User", user_}, {"X-ClickHouse-Key", password_}};
    auto res = client.Get("/?query=SELECT+1", headers);
    if (!res) {
        last_error_ = "ClickHouse unreachable at " + host_ + ":" + std::to_string(port_);
        return false;
    }
    if (res->status == 401 || res->status == 403) {
        last_error_ = "ClickHouse authentication failed (HTTP " + std::to_string(res->status) + "): " + res->body;
        return false;
    }
    if (res->status != 200) {
        last_error_ = "ClickHouse error (HTTP " + std::to_string(res->status) + "): " + res->body;
        return false;
    }
    return true;
}

std::shared_ptr<IDbSession> ClickHouseDriver::CreateSession() {
    if (!connected_) {
        last_error_ = "Driver not connected";
        return nullptr;
    }
    return std::make_shared<ClickHouseSession>(host_, port_, user_, password_, database_, write_transport_);
}

// ==================== ClickHouseSession 实现 ====================

ClickHouseSession::ClickHouseSession(const std::string& host, int port, const std::string& user,
                                     const std::string& password, const std::string& database,
                                     std::shared_ptr<ClickHouseWriteTransport> write_transport)
    : write_transport_(write_transport ? std::move(write_transport)
                                       : std::make_shared<ClickHouseWriteTransport>(host, port)),
      host_(host),
      port_(port),
      user_(user),
      password_(password),
      database_(database) {
    static std::atomic<uint64_t> sequence{0};
    exploration_query_id_ = "flowsql-exploration-" + std::to_string(getpid()) + "-" +
                            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                            std::to_string(++sequence);
}

bool ClickHouseSession::Ping() {
    httplib::Client client(host_, port_);
    client.set_connection_timeout(5);
    httplib::Headers headers = {{"X-ClickHouse-User", user_}, {"X-ClickHouse-Key", password_}};
    auto res = client.Get("/?query=SELECT+1", headers);
    return res && res->status == 200;
}

int ClickHouseSession::ExecuteSql(const char* sql) {
    last_error_.clear();
    httplib::Client client(host_, port_);
    client.set_connection_timeout(10);
    client.set_read_timeout(60);

    httplib::Headers headers = {{"X-ClickHouse-User", user_}, {"X-ClickHouse-Key", password_}};

    std::string path = "/?database=" + database_;
    auto res = client.Post(path, headers, std::string(sql), "text/plain");

    if (!res || res->status != 200) {
        last_error_ = res ? res->body : "Connection failed";
        return -1;
    }
    return 0;
}

namespace {

struct ClickHouseParameterizedSql {
    std::string sql;
    std::vector<DatabaseParameter> parameters;
};

const char* ClickHouseParameterType(DatabaseParameterKind kind) {
    switch (kind) {
        case DatabaseParameterKind::kInt64:
            return "Int64";
        case DatabaseParameterKind::kUInt64:
            return "UInt64";
        case DatabaseParameterKind::kDouble:
            return "Float64";
        case DatabaseParameterKind::kString:
        case DatabaseParameterKind::kBlob:
            return "String";
        case DatabaseParameterKind::kNull:
            return nullptr;
    }
    return nullptr;
}

bool RewriteClickHouseParameters(std::string_view sql, const DatabaseParameter* parameters, size_t parameter_count,
                                 ClickHouseParameterizedSql* output) {
    bool single_quoted = false;
    bool double_quoted = false;
    bool backtick_quoted = false;
    size_t parameter = 0;
    for (size_t index = 0; index < sql.size(); ++index) {
        const char character = sql[index];
        if (character == '\'' && !double_quoted && !backtick_quoted) {
            if (single_quoted && index + 1 < sql.size() && sql[index + 1] == '\'') {
                output->sql += "''";
                ++index;
                continue;
            }
            single_quoted = !single_quoted;
        } else if (character == '"' && !single_quoted && !backtick_quoted) {
            double_quoted = !double_quoted;
        } else if (character == '`' && !single_quoted && !double_quoted) {
            backtick_quoted = !backtick_quoted;
        }
        if (character != '?' || single_quoted || double_quoted || backtick_quoted) {
            output->sql += character;
            continue;
        }
        if (parameter >= parameter_count) return false;
        const auto& value = parameters[parameter++];
        if (value.kind == DatabaseParameterKind::kNull) {
            output->sql += "NULL";
            continue;
        }
        const size_t name = output->parameters.size();
        output->sql += "{p" + std::to_string(name) + ':' + ClickHouseParameterType(value.kind) + '}';
        output->parameters.push_back(value);
    }
    return parameter == parameter_count && !single_quoted && !double_quoted && !backtick_quoted;
}

std::string ClickHouseParameterValue(const DatabaseParameter& parameter) {
    switch (parameter.kind) {
        case DatabaseParameterKind::kInt64:
            return std::to_string(parameter.int64_value);
        case DatabaseParameterKind::kUInt64:
            return std::to_string(parameter.uint64_value);
        case DatabaseParameterKind::kDouble: {
            std::ostringstream text;
            text << std::setprecision(std::numeric_limits<double>::max_digits10) << parameter.double_value;
            return text.str();
        }
        case DatabaseParameterKind::kString:
        case DatabaseParameterKind::kBlob: {
            // ClickHouse parses HTTP String parameters in escaped-text format.
            // Escape transport control bytes; the prepared value remains a borrowed binary span.
            const auto bytes =
                std::string_view(parameter.data ? static_cast<const char*>(parameter.data) : "", parameter.size);
            constexpr char hex[] = "0123456789ABCDEF";
            std::string escaped;
            for (const unsigned char byte : bytes) {
                if (byte == '\\')
                    escaped += "\\\\";
                else if (byte < 32 || byte == 127) {
                    escaped += "\\x";
                    escaped += hex[byte >> 4];
                    escaped += hex[byte & 15];
                } else
                    escaped += static_cast<char>(byte);
            }
            return escaped;
        }
        case DatabaseParameterKind::kNull:
            return {};
    }
    return {};
}

}  // namespace

int ClickHouseSession::ExecuteParameterizedHttp(const std::string& sql, const DatabaseParameter* parameters,
                                                size_t parameter_count) {
    // HTTP query parameters must encode their entire byte span, including embedded NUL.
    // httplib::encode_url stops at NUL and leaves '&', '%' and '=' unescaped.
    const auto encode_parameter = [](std::string_view bytes) {
        constexpr char hex[] = "0123456789ABCDEF";
        std::string encoded;
        for (const unsigned char byte : bytes) {
            if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
                byte == '-' || byte == '_' || byte == '.' || byte == '~') {
                encoded += static_cast<char>(byte);
            } else {
                encoded += '%';
                encoded += hex[byte >> 4];
                encoded += hex[byte & 15];
            }
        }
        return encoded;
    };
    std::string path = "/?database=" + httplib::detail::encode_url(database_);
    for (size_t index = 0; index < parameter_count; ++index) {
        path +=
            "&param_p" + std::to_string(index) + '=' + encode_parameter(ClickHouseParameterValue(parameters[index]));
    }
    httplib::Client client(host_, port_);
    client.set_connection_timeout(10);
    client.set_read_timeout(60);
    const httplib::Headers headers = {{"X-ClickHouse-User", user_}, {"X-ClickHouse-Key", password_}};
    auto response = client.Post(path, headers, sql, "text/plain");
    if (!response || response->status != 200) {
        last_error_ = response ? response->body : "Connection failed";
        return -1;
    }
    return 0;
}

int ClickHouseSession::ExecutePrepared(const char* sql, const DatabaseParameter* parameters, size_t parameter_count) {
    last_error_.clear();
    if (!sql || (parameter_count != 0 && !parameters)) {
        last_error_ = "invalid prepared command";
        return -1;
    }
    ClickHouseParameterizedSql rewritten;
    if (!RewriteClickHouseParameters(sql, parameters, parameter_count, &rewritten)) {
        last_error_ = "prepared command parameter count mismatch";
        return -1;
    }
    return ExecuteParameterizedHttp(rewritten.sql, rewritten.parameters.data(), rewritten.parameters.size());
}

int ClickHouseSession::ExecutePreparedBatch(const char* sql, const DatabaseParameter* parameters,
                                            size_t parameters_per_execution, size_t execution_count) {
    last_error_.clear();
    if (!sql || (execution_count != 0 && (!parameters || parameters_per_execution == 0)) ||
        (execution_count != 0 && parameters_per_execution > std::numeric_limits<size_t>::max() / execution_count)) {
        last_error_ = "invalid prepared batch";
        return -1;
    }
    if (execution_count == 0) return 0;
    const std::string source(sql);
    const auto values = source.find("VALUES(");
    if (values == std::string::npos || source.back() != ')') {
        last_error_ = "ClickHouse prepared batch requires INSERT VALUES tuple";
        return -1;
    }
    const std::string prefix = source.substr(0, values + 6);
    const std::string tuple = source.substr(values + 6);
    ClickHouseParameterizedSql rewritten;
    rewritten.sql = prefix;
    for (size_t execution = 0; execution < execution_count; ++execution) {
        if (execution) rewritten.sql += ',';
        if (!RewriteClickHouseParameters(tuple, parameters + execution * parameters_per_execution,
                                         parameters_per_execution, &rewritten)) {
            last_error_ = "prepared batch parameter count mismatch";
            return -1;
        }
    }
    const int result =
        ExecuteParameterizedHttp(rewritten.sql, rewritten.parameters.data(), rewritten.parameters.size());
    return result < 0
               ? -1
               : static_cast<int>(std::min(execution_count, static_cast<size_t>(std::numeric_limits<int>::max())));
}

int ClickHouseSession::ExecuteQueryArrow(const char* sql, std::vector<std::shared_ptr<arrow::RecordBatch>>* batches) {
    last_error_.clear();
    auto projection = ResolveProjection(*this, sql);
    if (!projection.ok()) {
        last_error_ = projection.status().ToString();
        return -1;
    }
    std::string full_sql = std::string(sql) + "\nFORMAT ArrowStream";

    httplib::Client client(host_, port_);
    client.set_connection_timeout(10);
    client.set_read_timeout(60);

    httplib::Headers headers = {{"X-ClickHouse-User", user_}, {"X-ClickHouse-Key", password_}};

    std::string path = "/?database=" + database_;
    auto res = client.Post(path, headers, full_sql, "text/plain");

    if (!res || res->status != 200) {
        last_error_ = res ? res->body : "Connection failed";
        return -1;
    }

    if (ParseArrowStream(res->body, batches) != 0) return -1;
    for (auto& batch : *batches) {
        auto managed = projection->Bind(batch->schema());
        if (!managed.ok()) {
            last_error_ = managed.status().ToString();
            return -1;
        }
        std::vector<std::shared_ptr<arrow::Array>> columns = batch->columns();
        for (int i = 0; i < batch->num_columns(); ++i) {
            const auto& field = (*managed)->field(i);
            if (field->type()->id() == arrow::Type::FIXED_SIZE_BINARY &&
                columns[i]->type_id() != arrow::Type::FIXED_SIZE_BINARY) {
                arrow::FixedSizeBinaryBuilder builder(field->type());
                for (int64_t row = 0; row < batch->num_rows(); ++row) {
                    arrow::Status status;
                    if (columns[i]->IsNull(row))
                        status = builder.AppendNull();
                    else {
                        std::string_view value;
                        if (columns[i]->type_id() == arrow::Type::BINARY)
                            value = static_cast<const arrow::BinaryArray&>(*columns[i]).GetView(row);
                        else if (columns[i]->type_id() == arrow::Type::STRING)
                            value = static_cast<const arrow::StringArray&>(*columns[i]).GetView(row);
                        else {
                            last_error_ = "invalid fixed binary physical type";
                            return -1;
                        }
                        if (value.size() != static_cast<size_t>(builder.byte_width())) {
                            last_error_ = "invalid fixed binary database length";
                            return -1;
                        }
                        status = builder.Append(value);
                    }
                    if (!status.ok()) {
                        last_error_ = status.ToString();
                        return -1;
                    }
                }
                if (!builder.Finish(&columns[i]).ok()) return -1;
            }
        }
        batch = arrow::RecordBatch::Make(*managed, batch->num_rows(), std::move(columns));
        const auto valid = batch->ValidateFull();
        if (!valid.ok()) {
            last_error_ = valid.ToString();
            return -1;
        }
    }
    return 0;
}

int ClickHouseSession::WriteArrowBatches(const char* table,
                                         const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches) {
    return WriteArrowBatchesWithPool(table, batches, arrow::default_memory_pool());
}

void ClickHouseSession::CancelInsert() { write_transport_->client.stop(); }

int ClickHouseSession::WriteArrowBatchesWithPool(const char* table,
                                                 const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches,
                                                 arrow::MemoryPool* pool) {
    last_error_.clear();
    insert_sent_ = false;
    if (!table || !*table || !pool) {
        last_error_ = "invalid Arrow write table or memory pool";
        return EINVAL;
    }
    if (batches.empty()) return 0;
    for (const auto& batch : batches) {
        if (!batch || !batch->schema()->Equals(*batches.front()->schema(), false)) {
            last_error_ = "Arrow write batch schema mismatch";
            return EINVAL;
        }
    }

    std::shared_ptr<arrow::Buffer> body;
    const int serialized = SerializeArrowStream(batches, pool, &body);
    if (serialized != 0) return serialized;

    std::string query = "INSERT INTO " + QuoteIdentifier(table) + " FORMAT ArrowStream";
    std::string path = "/?database=" + httplib::detail::encode_url(database_) +
                       "&async_insert=0&wait_end_of_query=1&query=" + httplib::detail::encode_url(query);

    httplib::Headers headers = {{"X-ClickHouse-User", user_}, {"X-ClickHouse-Key", password_}};

    std::lock_guard<std::mutex> lock(write_transport_->mutex);
    insert_sent_ = true;
    auto res = write_transport_->client.Post(
        path, headers, static_cast<size_t>(body->size()),
        [body](size_t offset, size_t length, httplib::DataSink& sink) {
            return sink.write(reinterpret_cast<const char*>(body->data()) + offset, length);
        },
        "application/octet-stream");
    if (!res || res->status != 200) {
        last_error_ = res ? res->body : "Connection failed";
        return -1;
    }
    return 0;
}

int ClickHouseSession::ParseArrowStream(const std::string& body,
                                        std::vector<std::shared_ptr<arrow::RecordBatch>>* batches) {
    auto buffer = arrow::Buffer::FromString(body);
    auto buf_reader = std::make_shared<arrow::io::BufferReader>(buffer);

    auto reader_result = arrow::ipc::RecordBatchStreamReader::Open(buf_reader);
    if (!reader_result.ok()) {
        last_error_ = reader_result.status().ToString();
        return -1;
    }
    auto reader = *reader_result;

    while (true) {
        std::shared_ptr<arrow::RecordBatch> batch;
        auto status = reader->ReadNext(&batch);
        if (!status.ok()) {
            last_error_ = status.ToString();
            return -1;
        }
        if (!batch) break;
        batches->push_back(batch);
    }
    if (batches->empty()) {
        auto empty = arrow::RecordBatch::MakeEmpty(reader->schema());
        if (!empty.ok()) {
            last_error_ = empty.status().ToString();
            return -1;
        }
        batches->push_back(*empty);
    }
    return 0;
}

int ClickHouseSession::SerializeArrowStream(const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches,
                                            arrow::MemoryPool* pool, std::shared_ptr<arrow::Buffer>* body) {
    auto schema = batches[0]->schema();
    auto buffer_output_result = arrow::io::BufferOutputStream::Create(4096, pool);
    if (!buffer_output_result.ok()) {
        last_error_ = buffer_output_result.status().ToString();
        return buffer_output_result.status().IsOutOfMemory() ? ENOSPC : EIO;
    }
    auto buffer_output = *buffer_output_result;

    auto options = arrow::ipc::IpcWriteOptions::Defaults();
    options.memory_pool = pool;
    auto writer_result = arrow::ipc::MakeStreamWriter(buffer_output, schema, options);
    if (!writer_result.ok()) {
        last_error_ = writer_result.status().ToString();
        return writer_result.status().IsOutOfMemory() ? ENOSPC : EIO;
    }
    auto writer = *writer_result;

    for (const auto& batch : batches) {
        auto status = writer->WriteRecordBatch(*batch);
        if (!status.ok()) {
            last_error_ = status.ToString();
            return status.IsOutOfMemory() ? ENOSPC : EIO;
        }
    }

    auto close_status = writer->Close();
    if (!close_status.ok()) {
        last_error_ = close_status.ToString();
        return close_status.IsOutOfMemory() ? ENOSPC : EIO;
    }

    auto buffer_result = buffer_output->Finish();
    if (!buffer_result.ok()) {
        last_error_ = buffer_result.status().ToString();
        return buffer_result.status().IsOutOfMemory() ? ENOSPC : EIO;
    }

    *body = *buffer_result;
    return 0;
}

int ClickHouseSession::BeginSnapshot(const DatabaseSnapshotOptions& options) {
    if (options.consistent_transaction) {
        last_error_ = "ClickHouse requires immutable_range or completed NPM run";
        return -1;
    }
    snapshot_timeout_ms_ = options.operation_timeout_ms;
    snapshot_client_ = std::make_shared<httplib::Client>(host_, port_);
    const auto duration = std::chrono::milliseconds(snapshot_timeout_ms_);
    snapshot_client_->set_connection_timeout(duration);
    snapshot_client_->set_read_timeout(duration);
    snapshot_client_->set_write_timeout(duration);
    return 0;
}
void ClickHouseSession::CancelSnapshot() {
    snapshot_cancelled_ = true;
    if (snapshot_client_) snapshot_client_->stop();
}
int ClickHouseSession::SnapshotPage(const char* sql, const DatabaseParameter* parameters, size_t count,
                                    std::shared_ptr<arrow::Schema> expected, uint32_t max_rows, uint64_t max_bytes,
                                    std::shared_ptr<arrow::RecordBatch>* output) {
    output->reset();
    last_error_.clear();
    if (snapshot_cancelled_) {
        last_error_ = "snapshot cancelled";
        return -1;
    }
    ClickHouseParameterizedSql rewritten;
    if (!RewriteClickHouseParameters(sql, parameters, count, &rewritten)) {
        last_error_ = "snapshot parameters invalid";
        return -1;
    }
    std::string path = "/?database=" + httplib::detail::encode_url(database_);
    for (size_t i = 0; i < count; ++i)
        path +=
            "&param_p" + std::to_string(i) + "=" + httplib::detail::encode_url(ClickHouseParameterValue(parameters[i]));
    rewritten.sql += " SETTINGS max_execution_time=" + std::to_string((snapshot_timeout_ms_ + 999) / 1000) +
                     ", max_result_rows=" + std::to_string(max_rows + 1) +
                     ", result_overflow_mode='throw' FORMAT ArrowStream";
    std::string body;
    httplib::Headers headers = {{"X-ClickHouse-User", user_}, {"X-ClickHouse-Key", password_}};
    httplib::Request request;
    request.method = "POST";
    request.path = path;
    request.headers = headers;
    request.set_header("Content-Type", "text/plain");
    request.body = rewritten.sql;
    request.content_receiver = [&](const char* data, size_t length, uint64_t, uint64_t) {
        if (snapshot_cancelled_ || length > max_bytes - body.size()) return false;
        body.append(data, length);
        return true;
    };
    auto response = snapshot_client_->send(request);
    if (!response || response->status != 200) {
        last_error_ = response ? "snapshot HTTP status " + std::to_string(response->status) + ": " + body
                               : "snapshot HTTP query failed or byte budget exceeded";
        return -1;
    }
    auto buffer = std::make_shared<arrow::io::BufferReader>(arrow::Buffer::FromString(body));
    auto opened = arrow::ipc::RecordBatchStreamReader::Open(buffer);
    if (!opened.ok()) {
        last_error_ = opened.status().ToString();
        return -1;
    }
    auto reader = *opened;
    const auto schema = reader->schema();
    if (schema->num_fields() != expected->num_fields()) {
        last_error_ = "snapshot metadata mismatch";
        return -1;
    }
    for (int i = 0; i < schema->num_fields(); ++i) {
        if (schema->field(i)->name() != expected->field(i)->name() ||
            !SnapshotPhysicalType("clickhouse", schema->field(i)->type()->ToString(),
                                  expected->field(i)->type()->id())) {
            last_error_ = "snapshot physical field mismatch: " + expected->field(i)->name();
            return -1;
        }
    }
    SnapshotRows rows;
    for (;;) {
        std::shared_ptr<arrow::RecordBatch> batch;
        auto status = reader->ReadNext(&batch);
        if (!status.ok()) {
            last_error_ = status.ToString();
            return -1;
        }
        if (!batch) break;
        if (batch->num_rows() + rows.size() > max_rows) {
            last_error_ = "snapshot row budget exceeded";
            return -1;
        }
        for (int64_t r = 0; r < batch->num_rows(); ++r) {
            std::vector<SnapshotCell> row;
            for (int c = 0; c < batch->num_columns(); ++c) {
                auto scalar = batch->column(c)->GetScalar(r);
                if (!scalar.ok()) {
                    last_error_ = scalar.status().ToString();
                    return -1;
                }
                if (!(*scalar)->is_valid)
                    row.push_back(std::nullopt);
                else if (expected->field(c)->type()->id() == arrow::Type::BOOL)
                    row.emplace_back((*scalar)->ToString() == "true"    ? "1"
                                     : (*scalar)->ToString() == "false" ? "0"
                                                                        : (*scalar)->ToString());
                else
                    row.emplace_back((*scalar)->ToString());
            }
            rows.push_back(std::move(row));
        }
    }
    return MakeSnapshotBatch(expected, rows, max_bytes, output, &last_error_);
}

void ClickHouseSession::KillExplorationQuery() {
    httplib::Client control(host_, port_);
    control.set_connection_timeout(std::chrono::milliseconds(500));
    control.set_read_timeout(std::chrono::milliseconds(500));
    control.set_write_timeout(std::chrono::milliseconds(500));
    control.Post("/", {{"X-ClickHouse-User", user_}, {"X-ClickHouse-Key", password_}},
                 "KILL QUERY WHERE query_id='" + exploration_query_id_ + "' SYNC", "text/plain");
}
void ClickHouseSession::Cancel() {
    if (snapshot_cancelled_.exchange(true)) return;
    KillExplorationQuery();
    if (snapshot_client_) snapshot_client_->stop();
}
int ClickHouseSession::Query(const char* sql, const DatabaseParameter* parameters, size_t count, uint32_t max_rows,
                             uint64_t max_bytes, ExplorationResult* output) {
    *output = {};
    last_error_.clear();
    if (snapshot_cancelled_) {
        last_error_ = "CANCELLED";
        return -1;
    }
    if (!snapshot_client_ || !ExplorationSelect(sql, "clickhouse") || !max_rows || !max_bytes) {
        last_error_ = "READ_ONLY";
        return -1;
    }
    ClickHouseParameterizedSql rewritten;
    if (!RewriteClickHouseParameters(sql, parameters, count, &rewritten)) {
        last_error_ = "INVALID_PARAMETERS";
        return -1;
    }
    auto encode = [](std::string_view input) {
        const char* hex = "0123456789ABCDEF";
        std::string value;
        for (unsigned char c : input) {
            if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
                value += c;
            else {
                value += '%';
                value += hex[c >> 4];
                value += hex[c & 15];
            }
        }
        return value;
    };
    std::string path = "/?database=" + encode(database_) + "&query_id=" + exploration_query_id_ +
                       "&readonly=2&max_execution_time=" + std::to_string(snapshot_timeout_ms_ / 1000.0) +
                       "&timeout_before_checking_execution_speed=0&max_result_rows=" + std::to_string(max_rows) +
                       "&result_overflow_mode=throw&output_format_json_quote_64bit_integers=1&output_format_json_quote_"
                       "decimals=1&output_format_json_quote_denormals=1";
    for (size_t i = 0; i < rewritten.parameters.size(); ++i)
        path += "&param_p" + std::to_string(i) + "=" + encode(ClickHouseParameterValue(rewritten.parameters[i]));
    httplib::Request request;
    request.method = "POST";
    request.path = path;
    request.headers = {{"X-ClickHouse-User", user_}, {"X-ClickHouse-Key", password_}};
    request.set_header("Content-Type", "text/plain");
    request.body = rewritten.sql + " FORMAT JSONCompact";
    std::string body;
    bool overflow = false;
    request.content_receiver = [&](const char* data, size_t size, uint64_t, uint64_t) {
        if (size > max_bytes - body.size()) {
            overflow = true;
            return false;
        }
        if (snapshot_cancelled_) return false;
        body.append(data, size);
        return true;
    };
    const auto start = std::chrono::steady_clock::now();
    if (snapshot_cancelled_) {
        last_error_ = "CANCELLED";
        return -1;
    }
    auto response = snapshot_client_->send(request);
    if (snapshot_cancelled_) {
        KillExplorationQuery();
        last_error_ = "CANCELLED";
        return -1;
    }
    if (overflow) {
        KillExplorationQuery();
        last_error_ = "RESULT_LIMIT";
        return -1;
    }
    if (!response || response->status != 200) {
        const bool timeout =
            body.find("TIMEOUT_EXCEEDED") != std::string::npos ||
            std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(snapshot_timeout_ms_);
        if (timeout) KillExplorationQuery();
        last_error_ =
            timeout ? "TIMEOUT"
            : body.find("TOO_MANY_ROWS") != std::string::npos || body.find("TOO_MANY_BYTES") != std::string::npos
                ? "RESULT_LIMIT"
                : "DATABASE_ERROR";
        return -1;
    }
    rapidjson::Document document;
    document.Parse(body.data(), body.size());
    if (document.HasParseError() || !document.IsObject() || !document.HasMember("meta") ||
        !document["meta"].IsArray() || !document.HasMember("data") || !document["data"].IsArray()) {
        last_error_ = "DATABASE_ERROR";
        return -1;
    }
    ExplorationResult result;
    std::vector<std::string> types;
    for (const auto& column : document["meta"].GetArray()) {
        if (!column.IsObject() || !column.HasMember("name") || !column["name"].IsString() ||
            !column.HasMember("type") || !column["type"].IsString()) {
            last_error_ = "DATABASE_ERROR";
            return -1;
        }
        std::string native = column["type"].GetString(), type = native;
        while ((type.rfind("Nullable(", 0) == 0 || type.rfind("LowCardinality(", 0) == 0) && type.back() == ')')
            type = type.substr(type.find('(') + 1, type.size() - type.find('(') - 2);
        types.push_back(type);
        result.columns.push_back({column["name"].GetString(), native});
    }
    uint64_t bytes = 0;
    for (const auto& values : document["data"].GetArray()) {
        if (!values.IsArray() || values.Size() != types.size() || result.rows.size() >= max_rows) {
            last_error_ = "RESULT_LIMIT";
            return -1;
        }
        std::vector<ExplorationValue> row;
        for (size_t c = 0; c < types.size(); ++c) {
            const auto& cell = values[c];
            const auto& type = types[c];
            bytes += 16 + (cell.IsString() ? cell.GetStringLength() : 0);
            if (bytes > max_bytes) {
                last_error_ = "RESULT_LIMIT";
                return -1;
            }
            if (cell.IsNull()) {
                row.emplace_back(std::monostate{});
                continue;
            }
            std::string text;
            if (cell.IsString())
                text.assign(cell.GetString(), cell.GetStringLength());
            else if (cell.IsInt64())
                text = std::to_string(cell.GetInt64());
            else if (cell.IsUint64())
                text = std::to_string(cell.GetUint64());
            else if (cell.IsBool())
                text = cell.GetBool() ? "1" : "0";
            else if (cell.IsDouble()) {
                std::ostringstream stream;
                stream << std::setprecision(17) << cell.GetDouble();
                text = stream.str();
            } else {
                last_error_ = "UNSUPPORTED_TYPE";
                return -1;
            }
            const auto kind = type.rfind("Int", 0) == 0 || type.rfind("UInt", 0) == 0 ? "integer"
                              : type.rfind("Float", 0) == 0                           ? "number"
                              : type.rfind("Decimal", 0) == 0                         ? "decimal"
                              : type == "Bool"                                        ? "boolean"
                                                                                      : "text";
            try {
                row.push_back(ExplorationText(text, kind));
            } catch (...) {
                last_error_ = "UNSUPPORTED_TYPE";
                return -1;
            }
        }
        result.rows.push_back(std::move(row));
    }
    *output = std::move(result);
    return 0;
}

}  // namespace database
}  // namespace flowsql
