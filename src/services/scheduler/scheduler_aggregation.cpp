// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "scheduler_aggregation.h"

#include <arrow/api.h>
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <arrow/util/byte_size.h>
#include <framework/core/filter_expression.h>
#include <framework/core/sql_parser.h>
#include <framework/interfaces/idatabase_channel.h>
#include <framework/interfaces/idatabase_result_binding.h>
#include <charconv>
#include <set>

#include "scheduler_internal_utils.h"

namespace flowsql::scheduler {
namespace {
using Stream = std::shared_ptr<arrow::ipc::RecordBatchStreamReader>;

// The IPC buffer is borrowed until the following Next(). The consumer finishes each batch before advancing.
arrow::Result<Stream> OpenStream(const uint8_t* data, size_t size) {
    return arrow::ipc::RecordBatchStreamReader::Open(
        std::make_shared<arrow::io::BufferReader>(std::make_shared<arrow::Buffer>(data, size)));
}

class DatabaseInput {
 public:
    arrow::Status Open(IDatabaseChannel* source, const std::string& sql,
                       const std::vector<DatabaseResultColumn>& columns = {}) {
        if (std::string(source->Category()) == "clickhouse") {
            if (source->ExecuteQueryArrow(sql.c_str(), &batches_) || batches_.empty())
                return arrow::Status::IOError("aggregate_read: ", source->GetLastError());
            schema = batches_.front()->schema();
            return arrow::Status::OK();
        }
        IBatchReader* raw = nullptr;
        if (source->CreateReader(sql.c_str(), &raw))
            return arrow::Status::IOError("aggregate_read: ", source->GetLastError());
        reader_.reset(raw);
        ARROW_RETURN_NOT_OK(BindResultColumns(raw, columns));
        const uint8_t* data;
        size_t size;
        if (raw->GetSchema(&data, &size)) return arrow::Status::IOError("aggregate_read: ", raw->GetLastError());
        ARROW_ASSIGN_OR_RAISE(auto stream, OpenStream(data, size));
        schema = stream->schema();
        return arrow::Status::OK();
    }

    AggregateBatch Next() {
        if (!reader_) {
            if (index_ == batches_.size()) return nullptr;
            return std::move(batches_[index_++]);
        }
        for (;;) {
            if (stream_) {
                ARROW_ASSIGN_OR_RAISE(auto batch, stream_->Next());
                if (batch) return batch;
                stream_.reset();
            }
            const uint8_t* data;
            size_t size;
            const int rc = reader_->Next(&data, &size);
            if (rc == 1) return nullptr;
            if (rc) {
                std::string issue = reader_->GetLastError();
                if (issue.find("storage type conflict") != std::string::npos)
                    return arrow::Status::Invalid("aggregate_bind: ", issue);
                if (issue == "integer overflow") return arrow::Status::Invalid("aggregate_overflow: ", issue);
                return arrow::Status::IOError("aggregate_read: ", issue);
            }
            ARROW_ASSIGN_OR_RAISE(stream_, OpenStream(data, size));
        }
    }
    std::shared_ptr<arrow::Schema> schema;

 private:
    struct Release {
        void operator()(IBatchReader* reader) const {
            reader->Close();
            reader->Release();
        }
    };
    std::unique_ptr<IBatchReader, Release> reader_;
    Stream stream_;
    std::vector<std::shared_ptr<arrow::RecordBatch>> batches_;
    size_t index_ = 0;
};

void CollectFields(const FilterExpr& expr, std::set<std::string>* fields) {
    if (expr.kind == FilterExprKind::kField) fields->insert(expr.field_name);
    for (const auto& child : expr.operands) CollectFields(*child, fields);
}

arrow::Status Bind(const SqlStatement& stmt, const std::shared_ptr<arrow::Schema>& schema, AggregatePlan* plan) {
    for (const auto& field : schema->fields()) {
        const auto& meta = field->metadata();
        if (arrow::is_decimal(field->type()->id()) ||
            (meta && meta->Contains("native_type") && *meta->Get("native_type") == "decimal"))
            return arrow::Status::Invalid("aggregate_bind: Decimal is not an exact supported input: ", field->name());
    }
    std::string issue;
    if (!BindAggregation(stmt.aggregation, schema, plan, &issue)) return arrow::Status::Invalid(issue);
    return arrow::Status::OK();
}

// SQLite integer SUM has an intermediate overflow check. A nonnegative lower bound makes it equivalent
// to checking the exact final sum. Rebuild the predicate from the bound grammar, never splice WHERE text.
bool NonnegativeSum(const AggregateQuery& query) {
    const auto& f = query.filter;
    return query.columns.size() == 1 && query.columns[0].kind == AggregateKind::Sum && f &&
           f->kind == FilterExprKind::kCompare && f->compare_op == FilterCompareOp::kGreaterEqual &&
           f->operands[0]->kind == FilterExprKind::kField && f->operands[0]->field_name == query.columns[0].field &&
           f->operands[1]->literal.kind == FilterLiteralKind::kInteger && f->operands[1]->literal.text.front() != '-';
}

AggregateBatch ReadScalar(DatabaseInput* input, const AggregatePlan& plan, uint64_t budget) {
    ARROW_ASSIGN_OR_RAISE(auto batch, input->Next());
    if (!batch || batch->num_rows() != 1) return arrow::Status::IOError("aggregate_read: missing aggregate row");
    arrow::Int64Builder builder;
    if (batch->num_columns() == 2 && !batch->column(1)->IsNull(0))
        return arrow::Status::Invalid("aggregate_bind: SQLite value does not match integer declaration");
    if (batch->column(0)->IsNull(0)) {
        if (!plan.output->field(0)->nullable()) return arrow::Status::Invalid("aggregate_read: unexpected null count");
        ARROW_RETURN_NOT_OK(builder.AppendNull());
    } else if (batch->column(0)->type_id() == arrow::Type::INT64) {
        ARROW_RETURN_NOT_OK(builder.Append(static_cast<const arrow::Int64Array&>(*batch->column(0)).Value(0)));
    } else {
        ARROW_ASSIGN_OR_RAISE(auto scalar, batch->column(0)->GetScalar(0));
        auto text = scalar->ToString();
        int64_t value;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
            return arrow::Status::Invalid("aggregate_overflow: invalid integer aggregate");
        ARROW_RETURN_NOT_OK(builder.Append(value));
    }
    ARROW_ASSIGN_OR_RAISE(auto extra, input->Next());
    if (extra) return arrow::Status::IOError("aggregate_read: unexpected extra aggregate row");
    ARROW_ASSIGN_OR_RAISE(auto values, builder.Finish());
    auto result = arrow::RecordBatch::Make(plan.output, 1, {values});
    if (static_cast<uint64_t>(arrow::util::TotalBufferSize(*result)) > budget)
        return arrow::Status::CapacityError("aggregate_budget: result");
    return result;
}
// SQLite permits values of a different storage class even in declared integer columns. Check the
// original storage class alongside the projection before accepting the driver's converted values.
arrow::Status ValidateStorage(const arrow::RecordBatch& batch, int count) {
    for (int i = 0; i < count; ++i) {
        const auto& column = *batch.column(i);
        const auto& storage = static_cast<const arrow::StringArray&>(*batch.column(count + i));
        for (int64_t row = 0; row < batch.num_rows(); ++row) {
            if (column.IsNull(row)) continue;
            auto actual = storage.GetView(row);
            const auto type = column.type_id();
            if ((type == arrow::Type::STRING && actual == "text") || (arrow::is_floating(type) && actual == "real") ||
                ((arrow::is_integer(type) || type == arrow::Type::BOOL) && actual == "integer"))
                continue;
            return arrow::Status::Invalid("aggregate_bind: SQLite storage class does not match ", batch.column_name(i));
        }
    }
    return arrow::Status::OK();
}
}  // namespace

AggregateBatch ComputeDatabaseAggregation(IDatabaseChannel* source, const SqlStatement& stmt,
                                          AggregateExecution* execution, uint64_t budget_bytes,
                                          const std::function<bool()>& interrupted) {
    if (interrupted()) return arrow::Status::Cancelled("aggregate_cancel: interrupted");
    const auto& query = *stmt.aggregation;
    std::string dialect, name, table;
    if (!ParseDatabaseDestination(stmt.sources.front(), &dialect, &name, &table) || table.empty())
        return arrow::Status::Invalid("aggregate_bind: single database table required");
    const char delimiter = dialect == "postgres" || dialect == "postgresql" ? '"' : '`';
    const auto quote = [delimiter](const std::string& id) {
        std::string out(1, delimiter);
        for (char c : id) {
            out += c;
            if (c == delimiter) out += c;
        }
        return out + delimiter;
    };
    const auto dot = table.find('.');
    const auto from = " FROM " + (dot == table.npos ? quote(table)
                                                    : quote(table.substr(0, dot)) + "." + quote(table.substr(dot + 1)));
    std::set<std::string> fields;
    for (const auto& column : query.columns)
        if (!column.field.empty()) fields.insert(column.field);
    if (query.width_ms) fields.insert(query.time_field);
    if (query.filter) CollectFields(*query.filter, &fields);
    auto& plan = execution->plan;
    auto& sql = execution->source_sql;
    std::vector<DatabaseResultColumn> columns;
    std::string projection;
    for (const auto& field : fields) {
        if (!projection.empty()) projection += ", ";
        projection += quote(field);
    }
    if (query.columns.size() == 1 && fields.empty() && !query.filter) {
        ARROW_RETURN_NOT_OK(Bind(stmt, arrow::schema({}), &plan));
        sql = "SELECT COUNT(*)" + from;
        if (dialect == "sqlite") columns.push_back({0, arrow::int64(), false});
    } else if (dialect == "sqlite" && NonnegativeSum(query)) {
        DatabaseInput metadata;
        ARROW_RETURN_NOT_OK(metadata.Open(source, "SELECT " + projection + from + " LIMIT 0"));
        ARROW_RETURN_NOT_OK(Bind(stmt, metadata.schema, &plan));
        if (plan.input->field(0)->type()->id() == arrow::Type::INT64) {
            columns = {{0, arrow::int64(), true}, {1, arrow::int64(), true}};
            sql = "SELECT SUM(" + projection + "), MAX(CASE WHEN typeof(" + projection + ") <> 'integer' THEN 1 END)" +
                  from + " WHERE " + projection + " >= " + query.filter->operands[1]->literal.text;
        }
    }
    execution->source_computed = !sql.empty();
    const bool check_storage = dialect == "sqlite" && !execution->source_computed && !fields.empty();
    if (check_storage) {
        int index = static_cast<int>(fields.size());
        for (const auto& field : fields) {
            projection += ", typeof(" + quote(field) + ")";
            columns.push_back({index++, arrow::utf8(), false});
        }
    }
    if (!execution->source_computed) sql = "SELECT " + (projection.empty() ? "1" : projection) + from;
    DatabaseInput input;
    ARROW_RETURN_NOT_OK(input.Open(source, sql, columns));
    if (execution->source_computed) return ReadScalar(&input, plan, budget_bytes);
    ARROW_RETURN_NOT_OK(Bind(stmt, input.schema, &plan));
    auto next = [&]() -> AggregateBatch {
        ARROW_ASSIGN_OR_RAISE(auto batch, input.Next());
        if (batch && check_storage) ARROW_RETURN_NOT_OK(ValidateStorage(*batch, fields.size()));
        return batch;
    };
    return ComputeAggregation(plan, next, budget_bytes, interrupted);
}
}  // namespace flowsql::scheduler
