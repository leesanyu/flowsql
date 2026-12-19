// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "database_channel.h"

#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <arrow/util/byte_size.h>
#include <httplib.h>
#include <libpq-fe.h>
#include <mysql/mysql.h>
#include <sys/socket.h>
#include <charconv>
#include <common/channel_dataset.hpp>
#include "drivers/clickhouse_driver.h"
#include "drivers/sqlite_batch_reader.h"
#include "managed_dataset.h"
#include "metadata_deadline.h"

namespace flowsql::database {
using arrow::Status;
namespace {
struct Connection {
    const std::unordered_map<std::string, std::string>& params;
    const char* get(const char* key, const char* fallback = "") const {
        auto it = params.find(key);
        return it == params.end() ? fallback : it->second.c_str();
    }
};

struct Wake {
    const TransferConsumer& consumer;
    Wake(const TransferConsumer& target, std::function<void()> fn) : consumer(target) { consumer.wake(std::move(fn)); }
    ~Wake() { consumer.wake({}); }
};

// The driver owns the current row. Flush the preceding batch synchronously before borrowing
// any more data. Account for offsets, validity and alignment as well as variable payload.
struct Rows {
    const TransferLimits& limits;
    const TransferConsumer& out;
    TransferReadStats& stats;
    arrow::ProxyMemoryPool pool{arrow::default_memory_pool()};
    std::shared_ptr<arrow::Schema> schema;
    std::vector<std::unique_ptr<arrow::ArrayBuilder>> columns;
    int64_t bytes = 0, count = 0;

    Status Bind(arrow::FieldVector fields) {
        schema = arrow::schema(std::move(fields));
        for (auto& field : schema->fields()) {
            ARROW_ASSIGN_OR_RAISE(auto column, arrow::MakeBuilder(field->type(), &pool));
            columns.push_back(std::move(column));
        }
        return out.bind(schema);
    }

    Status Flush() {
        if (!count) return Status::OK();
        arrow::ArrayVector arrays;
        for (auto& col : columns) {
            ARROW_ASSIGN_OR_RAISE(auto array, col->Finish());
            arrays.push_back(std::move(array));
        }
        auto batch = arrow::RecordBatch::Make(schema, count, std::move(arrays));
        stats.conversion_peak = pool.max_memory();
        bytes = count = 0;
        return out.write(batch);
    }

    template <class Get>
    Status Append(Get get) {
        if (out.interrupted()) return Status::Cancelled("transfer cancelled");
        int64_t size = 9 * columns.size();
        for (int i = 0; i < schema->num_fields(); ++i) size += get(i).size();
        stats.driver_peak = std::max(stats.driver_peak, size);
        if (size > limits.batch_bytes) return Status::CapacityError("transfer row exceeds batch byte limit");
        if (bytes + size > limits.batch_bytes || count == 4096) ARROW_RETURN_NOT_OK(Flush());
        for (int i = 0; i < schema->num_fields(); ++i) {
            auto v = get(i);
            auto* builder = columns[i].get();
            if (!v.data()) {
                ARROW_RETURN_NOT_OK(builder->AppendNull());
                continue;
            }
            auto append_number = [&](auto* typed) {
                typename std::remove_pointer_t<decltype(typed)>::value_type value;
                auto end = v.data() + v.size();
                auto parsed = std::from_chars(v.data(), end, value);
                if (parsed.ec != std::errc{} || parsed.ptr != end)
                    return Status::Invalid("invalid numeric field ", schema->field(i)->name());
                return typed->Append(value);
            };
            switch (schema->field(i)->type()->id()) {
                case arrow::Type::INT64:
                    ARROW_RETURN_NOT_OK(append_number(static_cast<arrow::Int64Builder*>(builder)));
                    break;
                case arrow::Type::UINT64:
                    ARROW_RETURN_NOT_OK(append_number(static_cast<arrow::UInt64Builder*>(builder)));
                    break;
                case arrow::Type::DOUBLE:
                    ARROW_RETURN_NOT_OK(append_number(static_cast<arrow::DoubleBuilder*>(builder)));
                    break;
                case arrow::Type::BINARY:
                    ARROW_RETURN_NOT_OK(static_cast<arrow::BinaryBuilder*>(builder)->Append(v));
                    break;
                default:
                    ARROW_RETURN_NOT_OK(static_cast<arrow::StringBuilder*>(builder)->Append(v));
            }
        }
        bytes += size;
        ++count;
        return Status::OK();
    }
};

Status MysqlRead(Connection c, const std::string& sql, Rows& rows) {
    std::unique_ptr<MYSQL, decltype(&mysql_close)> handle(mysql_init(nullptr), mysql_close);
    auto* db = handle.get();
    if (!db) return Status::IOError("mysql connection allocation failed");
    unsigned seconds = 10;
    unsigned long packet = rows.limits.batch_bytes;
    mysql_options(db, MYSQL_OPT_MAX_ALLOWED_PACKET, &packet);
    mysql_options(db, MYSQL_OPT_CONNECT_TIMEOUT, &seconds);
    mysql_options(db, MYSQL_OPT_READ_TIMEOUT, &seconds);
    mysql_options(db, MYSQL_SET_CHARSET_NAME, c.get("charset", "utf8mb4"));
    if (!mysql_real_connect(db, c.get("host", "localhost"), c.get("user", "root"), c.get("password"), c.get("database"),
                            std::stoi(c.get("port", "3306")), nullptr, 0))
        return Status::IOError(mysql_error(db));
    const int socket = db->net.fd;
    Wake wake(rows.out, [socket] { shutdown(socket, SHUT_RDWR); });
    if (mysql_real_query(db, sql.data(), sql.size())) return Status::IOError(mysql_error(db));
    std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> res(mysql_use_result(db), mysql_free_result);
    if (!res) return Status::IOError(mysql_error(db));
    // mysql_free_result drains outstanding rows unless the streaming connection has been interrupted.
    struct Stop {
        int socket;
        ~Stop() {
            if (socket >= 0) shutdown(socket, SHUT_RDWR);
        }
    } stop{socket};
    arrow::FieldVector fields;
    auto* metadata = mysql_fetch_fields(res.get());
    for (unsigned i = 0; i < mysql_num_fields(res.get()); ++i) {
        const auto& f = metadata[i];
        std::shared_ptr<arrow::DataType> type;
        switch (f.type) {
            case MYSQL_TYPE_TINY:
            case MYSQL_TYPE_SHORT:
            case MYSQL_TYPE_INT24:
            case MYSQL_TYPE_LONG:
            case MYSQL_TYPE_LONGLONG:
                type = (f.flags & UNSIGNED_FLAG) ? arrow::uint64() : arrow::int64();
                break;
            case MYSQL_TYPE_DOUBLE:
            case MYSQL_TYPE_FLOAT:
                type = arrow::float64();
                break;
            case MYSQL_TYPE_VARCHAR:
            case MYSQL_TYPE_STRING:
            case MYSQL_TYPE_VAR_STRING:
            case MYSQL_TYPE_BLOB:
            case MYSQL_TYPE_TINY_BLOB:
            case MYSQL_TYPE_MEDIUM_BLOB:
            case MYSQL_TYPE_LONG_BLOB:
                type = f.charsetnr == 63 ? arrow::binary() : arrow::utf8();
                break;
            default:
                return Status::Invalid("unsupported exact MySQL type: ", f.name);
        }
        fields.push_back(arrow::field(f.name, type, !(f.flags & NOT_NULL_FLAG)));
    }
    ARROW_RETURN_NOT_OK(rows.Bind(std::move(fields)));
    while (auto row = mysql_fetch_row(res.get())) {
        ++rows.stats.fetches;
        rows.stats.driver_peak = std::max<int64_t>(rows.stats.driver_peak, db->net.max_packet);
        auto lengths = mysql_fetch_lengths(res.get());
        ARROW_RETURN_NOT_OK(
            rows.Append([&](int i) { return row[i] ? std::string_view(row[i], lengths[i]) : std::string_view{}; }));
    }
    if (mysql_errno(db)) return Status::IOError(mysql_error(db));
    stop.socket = -1;
    return rows.Flush();
}

Status PgRead(Connection c, const std::string& sql, Rows& rows) {
    const char* keys[] = {"host", "port", "user", "password", "dbname", "connect_timeout", nullptr};
    const char* vals[] = {c.get("host", "127.0.0.1"),
                          c.get("port", "5432"),
                          c.get("user", "postgres"),
                          c.get("password"),
                          c.get("database", "postgres"),
                          "10",
                          nullptr};
    std::unique_ptr<PGconn, decltype(&PQfinish)> handle(PQconnectdbParams(keys, vals, 0), PQfinish);
    auto* db = handle.get();
    if (PQstatus(db) != CONNECTION_OK) return Status::IOError("PostgreSQL connection failed");
    Wake wake(rows.out, [socket = PQsocket(db)] { shutdown(socket, SHUT_RDWR); });
    // Single-row mode still lets libpq allocate the whole wire row. Describe without
    // executing, then have the server replace oversized variable fields with a marker.
    using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;
    Result prepared(PQprepare(db, "", sql.c_str(), 0, nullptr), PQclear);
    if (PQresultStatus(prepared.get()) != PGRES_COMMAND_OK) return Status::IOError(PQerrorMessage(db));
    Result description(PQdescribePrepared(db, ""), PQclear);
    auto* r = description.get();
    if (PQresultStatus(r) != PGRES_COMMAND_OK) return Status::IOError(PQerrorMessage(db));
    arrow::FieldVector fields;
    for (int i = 0; i < PQnfields(r); ++i) {
        std::shared_ptr<arrow::DataType> type;
        switch (PQftype(r, i)) {
            case 20:
            case 21:
            case 23:
                type = arrow::int64();
                break;
            case 700:
            case 701:
                type = arrow::float64();
                break;
            case 25:
            case 1042:
            case 1043:
                type = arrow::utf8();
                break;
            default:
                return Status::Invalid("unsupported exact PostgreSQL type: ", PQfname(r, i));
        }
        fields.push_back(arrow::field(PQfname(r, i), type));
    }

    std::string aliases, projection, bytes = "0::bigint";
    for (int i = 0; i < PQnfields(r); ++i) {
        auto name = "f" + std::to_string(i);
        if (i) aliases += ",";
        aliases += name;
        projection += ",CASE WHEN fits THEN " + name + " END";
        if (fields[i]->type()->id() == arrow::Type::STRING) bytes += "+coalesce(octet_length(" + name + "),0)";
    }
    ARROW_RETURN_NOT_OK(rows.Bind(std::move(fields)));
    std::string bounded = "SELECT fits" + projection + " FROM (SELECT t.*, (" + bytes +
                          ")<=" + std::to_string(rows.limits.batch_bytes) + " AS fits FROM (" + sql + "\n) AS t(" +
                          aliases + ") OFFSET 0) AS checked";
    if (!PQsendQueryParams(db, bounded.c_str(), 0, nullptr, nullptr, nullptr, nullptr, 0) || !PQsetSingleRowMode(db))
        return Status::IOError(PQerrorMessage(db));
    while (auto* r = PQgetResult(db)) {
        std::unique_ptr<PGresult, decltype(&PQclear)> owner(r, PQclear);
        rows.stats.driver_peak = std::max<int64_t>(rows.stats.driver_peak, PQresultMemorySize(r));
        const auto state = PQresultStatus(r);
        if (state != PGRES_SINGLE_TUPLE && state != PGRES_TUPLES_OK) return Status::IOError(PQresultErrorMessage(r));
        if (state == PGRES_TUPLES_OK) return rows.Flush();
        ++rows.stats.fetches;
        if (*PQgetvalue(r, 0, 0) != 't') return Status::CapacityError("transfer row exceeds batch byte limit");
        ARROW_RETURN_NOT_OK(rows.Append([&](int i) {
            ++i;
            return PQgetisnull(r, 0, i) ? std::string_view{}
                                        : std::string_view(PQgetvalue(r, 0, i), PQgetlength(r, 0, i));
        }));
    }
    return Status::IOError("PostgreSQL result ended before completion");
}
class Stream final : public arrow::ipc::Listener {
 public:
    explicit Stream(Rows& rows) : rows(rows) {}
    Status OnSchemaDecoded(std::shared_ptr<arrow::Schema> schema) override { return rows.out.bind(std::move(schema)); }
    Status OnRecordBatchDecoded(std::shared_ptr<arrow::RecordBatch> batch) override {
        ++rows.stats.fetches;
        rows.stats.conversion_peak = rows.pool.max_memory();
        // ClickHouse may return a whole granule despite preferred_block_size_bytes.
        for (int64_t offset = 0; offset < batch->num_rows();) {
            int64_t count = batch->num_rows() - offset;
            while (true) {
                auto slice = batch->Slice(offset, count);
                ARROW_ASSIGN_OR_RAISE(auto bytes, arrow::util::ReferencedBufferSize(*slice));
                if (bytes <= rows.limits.batch_bytes) {
                    if (rows.out.interrupted()) return Status::Cancelled("transfer cancelled");
                    ARROW_RETURN_NOT_OK(rows.out.write(slice));
                    offset += count;
                    break;
                }
                if (count == 1) return Status::CapacityError("transfer row exceeds batch byte limit");
                count /= 2;
            }
        }
        return Status::OK();
    }
    Status OnEOS() override {
        done = true;
        return Status::OK();
    }
    bool done = false;

 private:
    Rows& rows;
};

Status ClickRead(Connection c, const std::string& sql, Rows& rows) {
    httplib::Client client(c.get("host", "127.0.0.1"), std::stoi(c.get("port", "8123")));
    client.set_connection_timeout(10);
    client.set_read_timeout(30);
    Wake wake(rows.out, [&] { client.stop(); });
    auto listener = std::make_shared<Stream>(rows);
    auto options = arrow::ipc::IpcReadOptions::Defaults();
    options.memory_pool = &rows.pool;
    arrow::ipc::StreamDecoder decoder(listener, options);
    Status status;
    httplib::Request req;
    req.method = "POST";
    req.path = "/?database=" + httplib::detail::encode_url(c.get("database", "default")) +
               "&max_block_size=128&preferred_block_size_bytes=" + std::to_string(rows.limits.batch_bytes / 2) +
               "&output_format_arrow_compression_method=none&output_format_arrow_string_as_string=1";
    req.headers = {{"X-ClickHouse-User", c.get("user", "default")}, {"X-ClickHouse-Key", c.get("password")}};
    req.body = sql + "\nFORMAT ArrowStream";
    req.response_handler = [](const auto& r) { return r.status == 200; };
    req.content_receiver = [&](const char* data, size_t size, uint64_t, uint64_t) {
        rows.stats.driver_peak = std::max<int64_t>(rows.stats.driver_peak, size);
        while (size) {
            auto need = decoder.next_required_size();
            if (listener->done || need <= 0 || need > rows.limits.budget_bytes / 4) {
                status = Status::CapacityError("ClickHouse transfer frame exceeds limit or follows EOS");
                return false;
            }
            rows.stats.ipc_peak = std::max(rows.stats.ipc_peak, need);
            const size_t part = std::min<size_t>(need, size);
            status = decoder.Consume(arrow::Buffer::FromString(std::string(data, part)));
            if (!status.ok()) return false;
            data += part;
            size -= part;
        }
        return true;
    };
    auto response = client.send(req);
    ARROW_RETURN_NOT_OK(status);
    if (!response || response->status != 200 || !listener->done)
        return Status::IOError("ClickHouse ArrowStream interrupted or incomplete");
    return Status::OK();
}

Status SqliteRead(IDatabaseChannel& db, const std::string& sql, Rows& rows) {
    IBatchReader* reader = nullptr;
    if (db.CreateReader(sql.c_str(), &reader)) return Status::IOError(db.GetLastError());
    struct Borrow {
        IBatchReader* reader;
        ~Borrow() {
            reader->Close();
            reader->Release();
        }
    } borrow{reader};
    static_cast<SqliteBatchReader*>(reader)->SetTransferLimit(rows.limits.batch_bytes, &rows.pool);
    Wake wake(rows.out, [reader] { reader->Cancel(); });
    const uint8_t* data = nullptr;
    size_t size = 0;
    auto open = [&] {
        return arrow::ipc::RecordBatchStreamReader::Open(
            std::make_shared<arrow::io::BufferReader>(arrow::Buffer::Wrap(data, size)));
    };
    if (reader->GetSchema(&data, &size)) return Status::Invalid(reader->GetLastError());
    ARROW_ASSIGN_OR_RAISE(auto schema, open());
    ARROW_RETURN_NOT_OK(rows.out.bind(schema->schema()));
    while (!rows.out.interrupted()) {
        ++rows.stats.fetches;
        int rc = reader->Next(&data, &size);
        if (rc == 1) return Status::OK();
        if (rc) return Status::IOError(reader->GetLastError());
        rows.stats.driver_peak =
            std::max<int64_t>(rows.stats.driver_peak, static_cast<SqliteBatchReader*>(reader)->PeakRowBytes());
        rows.stats.ipc_peak = std::max<int64_t>(rows.stats.ipc_peak, size);
        ARROW_ASSIGN_OR_RAISE(auto stream, open());
        ARROW_ASSIGN_OR_RAISE(auto batch, stream->Next());
        rows.stats.conversion_peak = rows.pool.max_memory();
        ARROW_RETURN_NOT_OK(rows.out.write(batch));
    }
    return Status::Cancelled("transfer cancelled");
}
}  // namespace

std::unique_ptr<ITransferInsert> DatabaseChannel::OpenTransferInsert() {
    if (type_ != "clickhouse") return {};
    Connection c{parameters_};
    return std::make_unique<ClickHouseSession>(c.get("host", "127.0.0.1"), std::stoi(c.get("port", "8123")),
                                               c.get("user", "default"), c.get("password"),
                                               c.get("database", "default"));
}

arrow::Result<TransferRelation> DatabaseChannel::InspectTransfer(const std::string& table) {
    auto session = session_factory_();
    if (!session) return Status::IOError("transfer metadata unavailable");
    const auto& source = *session->managed_source;
    PhysicalRelation object;
    object.relation = source.base;
    object.relation.name = table;
    ManagedDatasetMetadata metadata;
    DataSemanticsError error;
    TransferRelation result;
    result.writable = std::string_view(Connection{parameters_}.get("readonly")) != "true";
    if (source.Resolve(*session, &object, &metadata, &error, MetadataIoNow() + 10000, true)) {
        if (error.code == "NOT_FOUND") return result;
        return Status::Invalid(error.message);
    }
    auto& r = object.relation;
    result.identity =
        type_ + ":" + (type_ == "sqlite" || type_ == "clickhouse" ? r.identity : source.target + ":" + r.name);
    if (type_ == "mysql") {
        DatabaseParameter param;
        param.kind = DatabaseParameterKind::kString;
        param.data = table.data();
        param.size = table.size();
        ExplorationResult meta;
        auto& reader = dynamic_cast<IDatabaseExplorationSession&>(*session);
        if (reader.Query("SELECT @@server_uuid,ENGINE,TABLE_NAME FROM information_schema.TABLES WHERE "
                         "TABLE_SCHEMA=DATABASE() AND TABLE_NAME=?",
                         &param, 1, 2, 4096, &meta) ||
            meta.rows.size() != 1)
            return Status::Invalid("cannot confirm MySQL table identity and engine");
        const auto& row = meta.rows.front();
        result.identity =
            "mysql:" + std::get<std::string>(row[0]) + ":" + r.database + ":" + std::get<std::string>(row[2]);
        result.writable =
            result.writable && std::get_if<std::string>(&row[1]) && std::get<std::string>(row[1]) == "InnoDB";
    }
    result.columns = std::move(r.fields);
    for (auto& row : object.columns.rows) result.nullable.push_back(std::get<std::string>(row[2]) == "YES");
    return result;
}
Status DatabaseChannel::ReadTransfer(const std::string& sql, const TransferLimits& limits,
                                     const TransferConsumer& consumer, TransferReadStats* stats) {
    Rows rows{limits, consumer, *stats};
    if (type_ == "sqlite") return SqliteRead(*this, sql, rows);
    if (type_ == "postgres") return PgRead({parameters_}, sql, rows);
    if (type_ == "mysql") return MysqlRead({parameters_}, sql, rows);
    if (type_ == "clickhouse") return ClickRead({parameters_}, sql, rows);
    return Status::NotImplemented("driver does not support bounded reads");
}
}  // namespace flowsql::database
