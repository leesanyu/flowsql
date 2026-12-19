// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "database_transfer.h"
#include <arrow/util/byte_size.h>
#include <framework/interfaces/idatabase_arrow_write.h>
#include <framework/interfaces/idatabase_atomic_target.h>
#include <cmath>
#include <set>
#include "scheduler_batch_runtime.h"
#include "scheduler_internal_utils.h"

namespace flowsql::scheduler {
using arrow::Status;
namespace {
using Batch = std::shared_ptr<arrow::RecordBatch>;
using Clock = std::chrono::steady_clock;
std::string Quote(const std::string& name, const std::string& dialect) {
    char quote = dialect == "mysql" || dialect == "clickhouse" ? '`' : '"';
    std::string text(1, quote);
    for (char c : name) {
        if (c == quote) text += c;
        text += c;
    }
    return text + quote;
}

std::string Native(arrow::Type::type type, const std::string& dialect) {
    bool ch = dialect == "clickhouse";
    switch (type) {
        case arrow::Type::INT64:
            return ch ? "Int64" : "BIGINT";
        case arrow::Type::INT32:
            return ch ? "Int32" : "INTEGER";
        case arrow::Type::DOUBLE:
            return ch ? "Float64" : dialect == "mysql" ? "DOUBLE" : dialect == "sqlite" ? "REAL" : "DOUBLE PRECISION";
        case arrow::Type::STRING:
            return ch ? "String" : dialect == "mysql" ? "LONGTEXT" : "TEXT";
        case arrow::Type::BINARY:
            return ch ? "String" : dialect == "postgres" ? "BYTEA" : dialect == "mysql" ? "LONGBLOB" : "BLOB";
        case arrow::Type::UINT64:
            return ch ? "UInt64" : dialect == "mysql" ? "BIGINT UNSIGNED" : "";
        default:
            return {};
    }
}

bool Compatible(arrow::Type::type type, std::string native, const std::string& dialect) {
    auto value = ToLowerAscii(native);
    if (dialect == "clickhouse" && value.rfind("nullable(", 0) == 0) value = value.substr(9, value.size() - 10);
    if (value == ToLowerAscii(Native(type, dialect))) return true;
    if (type == arrow::Type::INT64 && dialect == "sqlite") return value == "integer" || value == "int";
    if (type == arrow::Type::INT32) return value == "int" || value == "bigint" || value == "int64";
    if (type == arrow::Type::STRING)
        return value == "text" || value == "mediumtext" || value.rfind("varchar(", 0) == 0 ||
               value.rfind("character varying(", 0) == 0;
    if (type == arrow::Type::DOUBLE && dialect == "sqlite") return value == "double" || value == "float";
    return false;
}

DatabaseParameter Parameter(const arrow::Array& col, int64_t row) {
    DatabaseParameter p;
    using K = DatabaseParameterKind;
    if (col.IsNull(row)) return p;
    switch (col.type_id()) {
        case arrow::Type::INT64:
            p.kind = K::kInt64;
            p.int64_value = static_cast<const arrow::Int64Array&>(col).Value(row);
            break;
        case arrow::Type::INT32:
            p.kind = K::kInt64;
            p.int64_value = static_cast<const arrow::Int32Array&>(col).Value(row);
            break;
        case arrow::Type::UINT64:
            p.kind = K::kUInt64;
            p.uint64_value = static_cast<const arrow::UInt64Array&>(col).Value(row);
            break;
        case arrow::Type::DOUBLE:
            p.kind = K::kDouble;
            p.double_value = static_cast<const arrow::DoubleArray&>(col).Value(row);
            break;
        default: {
            auto v = static_cast<const arrow::BinaryArray&>(col).GetView(row);
            p.kind = col.type_id() == arrow::Type::STRING ? K::kString : K::kBlob;
            p.data = v.data();
            p.size = v.size();
        }
    }
    return p;
}

struct Output {
    IDatabaseChannel& db;
    DatabaseDelivery& report;
    std::string table;
    std::string dialect = db.Category();
    TransferRelation target;
    std::string insert, tuple;
    std::shared_ptr<IDatabaseAtomicSession> tx;
    std::unique_ptr<ITransferInsert> columnar;
    std::shared_ptr<BlockTransformRunControl> control = SchedulerBatchRuntime::CurrentControl();
    std::function<void()> stop_read;
    Clock::time_point start = Clock::now();
    int64_t Elapsed() const {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
    }
    bool Interrupted() const { return control && (control->cancel_requested.load() || control->stop_requested.load()); }
    void Wake(std::function<void()> cancel) {
        stop_read = std::move(cancel);
        if (control) control->BindWake(stop_read);
    }
    ~Output() {
        if (control) control->BindWake({});
        if (tx) tx->Close();
    }

    Status Bind(std::shared_ptr<arrow::Schema> schema) {
        report.stage = "transfer_bind";
        report.schema = schema;
        bool create = target.columns.empty();
        int width = schema->num_fields();
        if (!width || width > 256 || (!create && width != static_cast<int>(target.columns.size())))
            return Status::Invalid("transfer column count mismatch");
        std::string ddl = "CREATE TABLE " + Quote(table, dialect) + " (";
        insert = "INSERT INTO " + Quote(table, dialect) + " (";
        tuple = "(";
        std::set<std::string> names;
        for (int i = 0; i < width; ++i) {
            auto& f = schema->field(i);
            auto name = Quote(f->name(), dialect);
            auto id = f->type()->id();
            auto native = Native(id, dialect);
            if (f->metadata() && f->metadata()->Contains("native_type") &&
                *f->metadata()->Get("native_type") == "decimal")
                return Status::Invalid("unsupported exact decimal: ", f->name());
            if (native.empty() || f->name().empty() || !names.insert(f->name()).second)
                return Status::Invalid("unsupported or ambiguous transfer column: ", f->name());
            if (!create &&
                (target.columns[i].name != f->name() || !Compatible(id, target.columns[i].native_type, dialect)))
                return Status::Invalid("transfer schema mismatch: ", f->name());
            if (i) {
                insert += ",";
                tuple += ",";
                ddl += ",";
            }
            insert += name;
            tuple += "?";
            ddl += name + " " + (dialect == "clickhouse" && f->nullable() ? "Nullable(" + native + ")" : native);
        }
        insert += ") VALUES ";
        tuple += ")";
        ddl += dialect == "clickhouse" ? ") ENGINE=MergeTree ORDER BY tuple()" : ")";
        if (dialect == "clickhouse") {
            columnar = dynamic_cast<IDatabaseTransfer&>(db).OpenTransferInsert();
            if (!columnar) return Status::Invalid("columnar transfer writer unavailable");
        } else {
            auto* atomic = dynamic_cast<IDatabaseAtomicTarget*>(&db);
            if (!atomic) return Status::Invalid("transactional transfer writer unavailable");
            auto s = atomic->AcquireAtomicSession({}, &tx);
            if (!s.ok()) return Status::IOError(s.message);
        }
        if (create && dialect == "mysql") ddl += " ENGINE=InnoDB";
        if (create && db.ExecuteSql(ddl.c_str()) < 0)
            return Status::IOError("transfer create table: ", db.GetLastError());
        report.stage = "transfer_read";
        return Status::OK();
    }

    // Count live payload and the high-water marks of the single synchronous pipeline.
    // Reserve driver space for native bind descriptors and the encoded request, whose
    // internal capacities libpq and libmysql do not both expose.
    bool Account(int64_t reserve = 0) {
        auto& read = report.read;
        auto total = read.driver_peak + read.conversion_peak + read.ipc_peak + report.pending_peak + report.write_peak +
                     report.snapshot_peak + report.driver_reservation;
        report.accounted_peak = std::max(report.accounted_peak, total);
        return total + reserve <= report.limits.budget_bytes;
    }

    Status Transaction(const Batch& batch) {
        auto begin = tx->Begin();
        if (!begin.ok()) return Status::IOError(begin.message);
        const int width = batch->num_columns();
        const int step = std::min(512, 2048 / width);
        std::vector<DatabaseParameter> params;
        params.reserve(step * width);
        int64_t sent = 0;
        auto abort = [&](const std::string& message) {
            auto rolled = tx->Rollback();
            report.not_sent_rows -= sent;
            if (rolled.ok())
                report.rolled_back_rows += sent;
            else
                report.unknown_rows += sent;
            return Status::IOError(message);
        };
        while (sent < batch->num_rows()) {
            if (Interrupted()) return abort("transfer cancelled");
            auto end = std::min<int64_t>(sent + step, batch->num_rows());
            std::string sql = insert;
            params.clear();
            for (auto r = sent; r < end; ++r) {
                if (r != sent) sql += ",";
                sql += tuple;
                for (const auto& col : batch->columns()) params.push_back(Parameter(*col, r));
            }
            report.write_peak =
                std::max<int64_t>(report.write_peak, sql.capacity() + params.capacity() * sizeof(DatabaseParameter));
            int64_t payload = 0;
            for (const auto& param : params) payload += param.size;
            report.driver_reservation =
                std::max<int64_t>(report.driver_reservation, 2 * (payload + sql.size()) + params.size() * 256);
            if (!Account()) return abort("transfer driver buffer exceeds budget");
            uint64_t affected;
            auto n = end - sent;
            sent = end;
            auto s = tx->ExecutePrepared(sql.c_str(), params.data(), params.size(), &affected);
            if (!s.ok() || affected != static_cast<uint64_t>(n))
                return abort(s.ok() ? "affected row mismatch" : s.message);
        }
        if (Interrupted()) return abort("transfer cancelled");
        report.stage = "transfer_commit";
        auto result = tx->Commit();
        if (result.outcome == DatabaseCommitOutcome::kCommitted && result.status.ok()) return Status::OK();
        report.not_sent_rows -= sent;
        if (result.outcome == DatabaseCommitOutcome::kRolledBack)
            report.rolled_back_rows += sent;
        else
            report.unknown_rows += sent;
        return Status::IOError(result.status.message);
    }
    Status Write(const Batch& batch) {
        const int64_t n = batch->num_rows();
        if (!report.batches) report.first_batch_us = Elapsed();
        ++report.batches;
        report.input_rows += n;
        report.not_sent_rows += n;
        report.stage = "transfer_write";
        if (Interrupted()) return Status::Cancelled("transfer cancelled");
        ARROW_RETURN_NOT_OK(batch->ValidateFull());
        for (int i = 0; i < batch->num_columns(); ++i) {
            if (!target.nullable.empty() && !target.nullable[i] && batch->column(i)->null_count())
                return Status::Invalid("NULL not accepted: ", batch->column_name(i));
        }
        ARROW_ASSIGN_OR_RAISE(auto size, arrow::util::ReferencedBufferSize(*batch));
        if (size > report.limits.batch_bytes) return Status::CapacityError("transfer batch exceeds limit");
        report.pending_peak = std::max(report.pending_peak, size);
        if (report.snapshot) report.snapshot_peak = std::max<int64_t>({report.snapshot_peak, size, 32768});
        if (!Account()) return Status::CapacityError("transfer exceeds memory budget");
        if (columnar) {
            if (!Account(4 * report.limits.batch_bytes)) return Status::CapacityError("transfer INSERT exceeds budget");
            if (control)
                control->BindWake([this] {
                    stop_read();
                    columnar->CancelInsert();
                });
            arrow::ProxyMemoryPool pool(arrow::default_memory_pool());
            auto rc = columnar->WriteArrowBatchesWithPool(table.c_str(), {batch}, &pool);
            if (control) control->BindWake(stop_read);
            report.write_peak = std::max(report.write_peak, pool.max_memory());
            Account();
            if (rc) {
                if (columnar->InsertSent()) {
                    report.not_sent_rows -= n;
                    report.unknown_rows += n;
                }
                return Status::IOError(columnar->GetLastError());
            }
        } else {
            if (control)
                control->BindWake([this] {
                    stop_read();
                    tx->Cancel();
                });
            auto status = Transaction(batch);
            if (control) control->BindWake(stop_read);
            ARROW_RETURN_NOT_OK(status);
        }
        report.not_sent_rows -= n;
        report.confirmed_rows += n;
        if (!report.confirmed_batches++) report.first_confirmation_us = Elapsed();
        if (Interrupted()) return Status::Cancelled("transfer cancelled after confirmation");
        if (report.snapshot) {
            report.stage = "result_capture";
            ARROW_RETURN_NOT_OK(report.snapshot->Append(batch));
        }
        report.stage = "transfer_read";
        return Status::OK();
    }
};
}  // namespace

Status TransferDatabase(IDatabaseChannel& source, IDatabaseChannel& target, const SqlStatement& stmt,
                        TaskResultStore* capture, DatabaseDelivery* report) {
    report->target = stmt.dest;
    report->stage = "transfer_bind";
    report->confirmation = std::string_view(target.Category()) == "clickhouse" ? "insert_response" : "transaction";
    auto* from = dynamic_cast<IDatabaseTransfer*>(&source);
    auto* to = dynamic_cast<IDatabaseTransfer*>(&target);
    std::string dialect, name, table, relation;
    if (!from || !to || stmt.compound_source ||
        !ParseDatabaseDestination(stmt.sources.at(0), &dialect, &name, &relation) || relation.empty() ||
        !ParseDatabaseDestination(stmt.dest, &dialect, &name, &table) || table.empty())
        return Status::Invalid("bounded transfer requires one source and explicit destination table");
    if (relation.size() >= 2 && (relation.front() == '"' || relation.front() == '`'))
        relation = relation.substr(1, relation.size() - 2);
    ARROW_ASSIGN_OR_RAISE(auto origin, from->InspectTransfer(relation));
    if (origin.columns.empty()) return Status::Invalid("source relation not found");
    Output output{target, *report, table};
    ARROW_ASSIGN_OR_RAISE(output.target, to->InspectTransfer(table));
    if (!output.target.writable) return Status::Invalid("transfer requires a writable target and MySQL InnoDB");
    if (origin.identity == output.target.identity) return Status::Invalid("cannot transfer into the source relation");
    if (capture) report->snapshot = capture->Snapshot();
    report->stage = "transfer_read";
    TransferConsumer consumer;
    consumer.interrupted = [&] { return output.Interrupted(); };
    consumer.wake = [&](auto fn) { output.Wake(std::move(fn)); };
    consumer.bind = [&](auto schema) { return output.Bind(std::move(schema)); };
    consumer.write = [&](const Batch& batch) { return output.Write(batch); };
    auto status = from->ReadTransfer(stmt.DatabaseQuery(), report->limits, consumer, &report->read);
    if (output.Interrupted()) return Status::Cancelled("transfer interrupted");
    ARROW_RETURN_NOT_OK(status);
    if (!report->schema) return Status::Invalid("missing source schema");
    if (!report->input_rows && report->snapshot) {
        report->stage = "result_capture";
        ARROW_ASSIGN_OR_RAISE(auto empty, arrow::RecordBatch::MakeEmpty(report->schema));
        ARROW_RETURN_NOT_OK(report->snapshot->Append(empty));
    }
    report->stage = "complete";
    return Status::OK();
}

std::string DatabaseDelivery::ReportJson() const {
    using namespace dataset;
    Json result(rapidjson::kObjectType);
    auto& a = result.GetAllocator();
    Value publication(rapidjson::kObjectType);
    Set(publication, "target", target, a);
    Set(publication, "state", state, a);
    Set(publication, "stage", stage, a);
    Set(publication, "confirmation", confirmation, a);
    Set(publication, "code", code, a);
    publication.AddMember("read_rows", input_rows, a)
        .AddMember("confirmed_rows", confirmed_rows, a)
        .AddMember("rolled_back_rows", rolled_back_rows, a)
        .AddMember("not_sent_rows", not_sent_rows, a)
        .AddMember("unknown_rows", unknown_rows, a)
        .AddMember("batches", batches, a)
        .AddMember("confirmed_batches", confirmed_batches, a)
        .AddMember("fetches", read.fetches, a)
        .AddMember("first_batch_us", first_batch_us, a)
        .AddMember("first_confirmation_us", first_confirmation_us, a)
        .AddMember("batch_bytes", limits.batch_bytes, a)
        .AddMember("budget_bytes", limits.budget_bytes, a)
        .AddMember("accounted_peak_bytes", accounted_peak, a)
        .AddMember("target_driver_reserved_bytes", driver_reservation, a)
        .AddMember("pending_peak_bytes", pending_peak, a)
        .AddMember("driver_peak_bytes", read.driver_peak, a)
        .AddMember("conversion_peak_bytes", read.conversion_peak, a)
        .AddMember("ipc_peak_bytes", read.ipc_peak, a)
        .AddMember("write_peak_bytes", write_peak, a)
        .AddMember("snapshot_peak_bytes", snapshot_peak, a);
    Value fields(rapidjson::kArrayType);
    if (schema)
        for (auto& field : schema->fields()) {
            Value item(rapidjson::kObjectType);
            Set(item, "name", field->name(), a);
            Set(item, "type", field->type()->ToString(), a);
            item.AddMember("nullable", field->nullable(), a);
            fields.PushBack(item, a);
        }
    publication.AddMember("fields", fields, a);
    result.AddMember("publication", publication, a);
    return Encode(result);
}
}  // namespace flowsql::scheduler
