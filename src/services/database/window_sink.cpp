// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "window_sink.h"
#include <atomic>
#include "database_plugin.h"

#include <algorithm>
#include <cctype>
#include <charconv>

namespace flowsql::database {
namespace {
bool Compatible(const arrow::Field& field, std::string type, const std::string& dialect) {
    std::transform(type.begin(), type.end(), type.begin(), [](unsigned char c) { return std::tolower(c); });
    const bool sqlite = dialect == "sqlite";
    const bool mysql = dialect == "mysql";
    switch (field.type()->id()) {
        case arrow::Type::INT64:
            return type == "bigint" || (sqlite && (type == "integer" || type == "int"));
        case arrow::Type::UINT64:
            return mysql && type == "bigint unsigned";
        case arrow::Type::DOUBLE:
            return sqlite ? type == "real" || type == "double" : type == (mysql ? "double" : "double precision");
        case arrow::Type::STRING: {
            if (type == "text" || (mysql && (type == "longtext" || type == "mediumtext"))) return true;
            // Only the generated status has a known upper bound ("watermark").
            const std::string prefix = mysql ? "varchar(" : "character varying(";
            if (field.name() != "window_status" || type.rfind(prefix, 0) != 0 || type.back() != ')') return false;
            unsigned width;
            auto end = type.data() + type.size() - 1;
            auto parsed = std::from_chars(type.data() + prefix.size(), end, width);
            return parsed.ec == std::errc{} && parsed.ptr == end && width >= 9;
        }
        default:
            return false;
    }
}
}  // namespace

std::optional<WindowTable> WindowTable::Parse(const std::string& target) {
    const auto first = target.find('.');
    auto dialect = target.substr(0, first);
    if (first == std::string::npos || (dialect != "sqlite" && dialect != "mysql" && dialect != "postgres"))
        return std::nullopt;
    const auto second = target.find('.', first + 1);
    if (second == std::string::npos || second == first + 1 || second + 1 == target.size() ||
        target.find('.', second + 1) != std::string::npos)
        return std::nullopt;
    return WindowTable{dialect, target.substr(first + 1, second - first - 1), target.substr(second + 1)};
}

arrow::Result<std::string> WindowTable::Bind(const arrow::Schema& schema, const TransferRelation& relation) const {
    using arrow::Status;
    if (relation.columns.empty()) return Status::Invalid("missing table: ", table);
    if (!relation.writable) return Status::Invalid("requires writable transactional table: ", table);
    const char delimiter = dialect == "mysql" ? '`' : '"';
    auto quote = [&](const std::string& name) {
        std::string result(1, delimiter);
        for (auto c : name) {
            if (c == delimiter) result += c;
            result += c;
        }
        return result + delimiter;
    };
    // InspectTransfer resolves PostgreSQL tables in public, independent of search_path.
    const auto target = dialect == "postgres" ? quote("public") + "." + quote(table) : quote(table);
    std::string insert = "INSERT INTO " + target + " (";
    for (int i = 0; i < schema.num_fields(); ++i) {
        const auto& field = *schema.field(i);
        const auto& cols = relation.columns;
        auto col = std::find_if(cols.begin(), cols.end(), [&](const auto& c) { return c.name == field.name(); });
        if (col == cols.end()) return Status::Invalid("missing column: ", field.name());
        if (field.nullable() && !relation.nullable[col - cols.begin()])
            return Status::Invalid("requires nullable column: ", field.name());
        if (!Compatible(field, col->native_type, dialect))
            return Status::Invalid("incompatible type: ", field.name(), " ", col->native_type);
        if (i) insert += ",";
        insert += quote(field.name());
    }
    if (schema.fields().size() != relation.columns.size()) return Status::Invalid("unexpected columns: ", table);
    return insert + ") VALUES ";
}

namespace {
DatabaseParameter Parameter(const arrow::Array& col, int64_t row) {
    DatabaseParameter value;
    if (col.IsNull(row)) return value;
    using Kind = DatabaseParameterKind;
    switch (col.type_id()) {
        case arrow::Type::INT64:
            value.kind = Kind::kInt64;
            value.int64_value = static_cast<const arrow::Int64Array&>(col).Value(row);
            break;
        case arrow::Type::UINT64:
            value.kind = Kind::kUInt64;
            value.uint64_value = static_cast<const arrow::UInt64Array&>(col).Value(row);
            break;
        case arrow::Type::DOUBLE:
            value.kind = Kind::kDouble;
            value.double_value = static_cast<const arrow::DoubleArray&>(col).Value(row);
            break;
        case arrow::Type::STRING: {
            auto text = static_cast<const arrow::StringArray&>(col).GetView(row);
            value.kind = Kind::kString;
            value.data = text.data();
            value.size = text.size();
            break;
        }
        default:
            throw std::logic_error("unbound window field");
    }
    return value;
}

class WindowWriter final : public IResultSinkWriter {
 public:
    WindowWriter(WindowTable table, std::shared_ptr<IDatabaseChannel> lease,
                 std::shared_ptr<IDatabaseAtomicSession> session)
        : table_(std::move(table)), lease_(std::move(lease)), session_(std::move(session)) {}
    ~WindowWriter() override { session_->Close(); }

    int Open(std::shared_ptr<arrow::Schema> schema) override {
        auto relation = dynamic_cast<IDatabaseTransfer&>(*lease_).InspectTransfer(table_.table);
        if (!relation.ok()) return Fail("WINDOW_TABLE_INSPECTION_FAILED", "sink_bind");
        auto insert = table_.Bind(*schema, *relation);
        if (!insert.ok()) return Fail("WINDOW_TABLE_INCOMPATIBLE", "sink_bind", insert.status().message());
        insert_ = *insert;
        schema_ = std::move(schema);
        std::lock_guard<std::mutex> lock(mutex_);
        report_.state = "open";
        report_.binding_json = R"({"confirmation":"transaction","mode":"append","replay_may_duplicate":true})";
        return 0;
    }

    int Write(const std::shared_ptr<arrow::RecordBatch>& batch) override {
        const auto rows = static_cast<uint64_t>(batch->num_rows());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            report_.input_rows += rows;
            report_.not_sent_rows += rows;
        }
        if (cancelled_) return Fail("CANCELLED", "sink_write");
        if (!schema_->Equals(batch->schema(), true)) return Fail("WINDOW_SCHEMA_CHANGED", "sink_write");
        const auto width = batch->num_columns();
        std::string tuple = "(?";
        for (int i = 1; i < width; ++i) tuple += ",?";
        tuple += ")";
        std::string sql = insert_;
        std::vector<DatabaseParameter> parameters;
        parameters.reserve(rows * width);
        for (int64_t row = 0; row < batch->num_rows(); ++row) {
            if (row) sql += ",";
            sql += tuple;
            for (const auto& col : batch->columns()) parameters.push_back(Parameter(*col, row));
        }
        if (!session_->Begin().ok()) return Fail("WINDOW_TRANSACTION_BEGIN_FAILED", "sink_begin");
        if (cancelled_) {
            session_->Rollback();
            return Fail("CANCELLED", "sink_write");
        }
        // One synchronous window page (up to 256 groups) per transaction.
        uint64_t affected = 0;
        DatabaseCommitOutcome outcome = DatabaseCommitOutcome::kUnknown;
        const char* stage = "sink_write";
        try {
            auto status = session_->ExecutePrepared(sql.c_str(), parameters.data(), parameters.size(), &affected);
            if (!status.ok() || affected != rows || cancelled_) {
                if (session_->Rollback().ok()) outcome = DatabaseCommitOutcome::kRolledBack;
            } else {
                stage = "sink_commit";
                auto result = session_->Commit();
                if (ValidDatabaseCommitResult(result)) outcome = result.outcome;
            }
        } catch (const std::exception&) {
            // A transport exception does not prove a rollback. Discard the session on exit.
            outcome = DatabaseCommitOutcome::kUnknown;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        report_.not_sent_rows -= rows;
        if (outcome == DatabaseCommitOutcome::kCommitted) {
            report_.confirmed_rows += rows;
            return 0;
        }
        if (outcome == DatabaseCommitOutcome::kRolledBack) {
            report_.rolled_back_rows += rows;
            report_.code = "WINDOW_TRANSACTION_ROLLED_BACK";
        } else {
            report_.unknown_rows += rows;
            report_.code = "WINDOW_TRANSACTION_UNKNOWN";
        }
        report_.state = "failed";
        report_.stage = stage;
        return EIO;
    }

    int Finish() override {
        std::lock_guard<std::mutex> lock(mutex_);
        report_.state = "finished";
        report_.code = "OK";
        report_.stage = "complete";
        return 0;
    }
    void Cancel() override {
        cancelled_ = true;
        session_->Cancel();
    }
    ResultSinkReport Report() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return report_;
    }

 private:
    int Fail(const char* code, const char* stage, std::string detail = {}) {
        std::lock_guard<std::mutex> lock(mutex_);
        report_.code = code;
        report_.stage = stage;
        report_.detail = std::move(detail);
        report_.state = cancelled_ ? "cancelled" : "failed";
        return cancelled_ ? ECANCELED : EIO;
    }
    WindowTable table_;
    std::shared_ptr<IDatabaseChannel> lease_;
    std::shared_ptr<IDatabaseAtomicSession> session_;
    std::shared_ptr<arrow::Schema> schema_;
    std::string insert_;
    std::atomic<bool> cancelled_{false};
    mutable std::mutex mutex_;
    ResultSinkReport report_;
};
}  // namespace

std::unique_ptr<IResultSinkWriter> MakeWindowWriter(WindowTable table, std::shared_ptr<IDatabaseChannel> lease,
                                                    std::shared_ptr<IDatabaseAtomicSession> session) {
    return std::make_unique<WindowWriter>(std::move(table), std::move(lease), std::move(session));
}

bool DatabasePlugin::SupportsWindowTarget(const std::string& target) { return WindowTable::Parse(target).has_value(); }

int DatabasePlugin::CreateWriter(const ResultSinkContext& context, std::unique_ptr<IResultSinkWriter>* writer) {
    if (!writer || context.contract_version != 1) return EINVAL;
    writer->reset();
    auto target = WindowTable::Parse(context.target);
    if (!target) return ENOTSUP;
    auto lease = AcquireChannel(target->dialect.c_str(), target->channel.c_str());
    if (!lease) return ENOENT;
    auto* atomic = dynamic_cast<IDatabaseAtomicTarget*>(lease.get());
    if (!atomic || !dynamic_cast<IDatabaseTransfer*>(lease.get())) return ENOTSUP;
    std::shared_ptr<IDatabaseAtomicSession> session;
    if (!atomic->AcquireAtomicSession({}, &session).ok()) return EIO;
    *writer = MakeWindowWriter(*target, std::move(lease), std::move(session));
    return 0;
}
}  // namespace flowsql::database
