// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#ifdef FLOWSQL_AGGREGATE_PROBE
#include <tests/test_task/aggregate_probe.h>
#endif
#include "scheduler_aggregation.h"

#include <arrow/api.h>
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <framework/core/filter_expression.h>
#include <framework/core/sql_parser.h>
#include <framework/interfaces/idatabase_channel.h>
#include <framework/interfaces/idatabase_result_binding.h>
#include <framework/interfaces/idataframe_metadata.h>
#include <framework/interfaces/ioperator.h>
#include <common/operator_contract_execution.hpp>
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

bool CheckAggregateOperators(IQuerier* querier, IChannel* source, const SqlStatement& stmt,
                             const std::vector<IOperator*>& ops, std::string* error) {
    using namespace dataset;
    Json fields(rapidjson::kArrayType);
    auto& a = fields.GetAllocator();
    if (auto* metadata = dynamic_cast<IDataFrameMetadata*>(source)) {
        auto schema = metadata->DescribeMetadata().schema;
        if (schema) {
            AggregatePlan plan;
            if (!BindAggregation(stmt.aggregation, schema, &plan, error)) return false;
            fields.CopyFrom(ArrowFields(*plan.output, a), a);
        }
    }
    // A lazy frame or database window still has known output names. Leave physical types pending.
    if (fields.Empty()) {
        for (const auto& column : stmt.aggregation->columns) {
            const auto kind = column.kind;
            Value type;
            if (kind == AggregateKind::Count || kind == AggregateKind::Start || kind == AggregateKind::End)
                type = Type("arrow", "int64", a);
            if (kind == AggregateKind::Avg) type = Type("arrow", "double", a);
            if (kind == AggregateKind::Status) type = Type("arrow", "string", a);
            auto field = Field(column.name, std::move(type), true, a);
            if (kind == AggregateKind::Key)
                field["nullable"].SetNull();
            else
                field["nullable"].SetBool(kind > AggregateKind::Count);
            fields.PushBack(field, a);
        }
    }
    auto* service = static_cast<IOperatorDataContract*>(querier->First(IID_OPERATOR_DATA_CONTRACT));
    for (size_t i = 0; i < ops.size(); ++i) {
        auto* op = ops[i];
        DataSemanticsError issue;
        contracts::Invocation invocation;
        auto fail = [&] {
            *error =
                "operator " + std::to_string(i + 1) + " " + op->Category() + "." + op->Name() + ": " + issue.message;
            if (invocation.check.IsObject() && invocation.check.HasMember("reasons"))
                *error += " " + Encode(invocation.check["reasons"]);
            return false;
        };
        if (contracts::Component(querier, dynamic_cast<IOperatorContractIdentity*>(op), op->Category(), op->Name(),
                                 &invocation.component, &issue))
            return fail();
        if (invocation.component.contract_state != "declared") break;
        OperatorContractSnapshot definition;
        if (!service) {
            *error = "declared contract service unavailable";
            return false;
        }
        if (service->Resolve(invocation.component.contract_ref.c_str(), &definition, &issue)) return fail();
        Json params(rapidjson::kObjectType), inputs(rapidjson::kArrayType), context(rapidjson::kObjectType);
        for (const auto& [key, value] : stmt.operator_with_params[i]) Set(params, key.c_str(), value, a);
        Value locator(rapidjson::kObjectType);
        Set(locator, "kind", "dataframe", a);
        Set(locator, "name", "temporary", a);
        auto snapshot = Snapshot("operator_stage", Token(), locator, fields, Value(rapidjson::kObjectType), "");
        Value input(rapidjson::kObjectType);
        Set(input, "port_id", Get((*definition.document)["inputs"][0], "port_id"), a);
        input.AddMember("input_index", 0, a).AddMember("snapshot", Copy(snapshot, a), a);
        inputs.PushBack(input, a);
        Value shapes(rapidjson::kArrayType);
        shapes.PushBack("dataframe", a);
        context.AddMember("input_shapes", shapes, a).AddMember("finite_aggregation", true, a);
        Set(context, "source", "temporary", a);
        if (contracts::CheckInvocation(querier, &invocation, dynamic_cast<IOperatorConfigAdapter*>(op), params, inputs,
                                       context, &issue))
            return fail();
        const auto& previews = invocation.check["output_previews"];
        if (previews.Empty() || previews[0]["expected_fields"].IsNull()) break;
        fields.CopyFrom(previews[0]["expected_fields"], a);
    }
    return true;
}

AggregateBatch ComputeDatabaseWindow(IDatabaseChannel* source, const SqlStatement& stmt, AggregateExecution* execution,
                                     uint64_t budget_bytes, const std::function<bool()>& interrupted) {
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
    fields.insert(query.time_field);
    if (query.filter) CollectFields(*query.filter, &fields);
    auto& plan = execution->plan;
    auto& sql = execution->source_sql;
    std::vector<DatabaseResultColumn> columns;
    std::string projection;
    for (const auto& field : fields) {
        if (!projection.empty()) projection += ", ";
        projection += quote(field);
    }
    const bool check_storage = dialect == "sqlite";
    if (check_storage) {
        int index = static_cast<int>(fields.size());
        for (const auto& field : fields) {
            projection += ", typeof(" + quote(field) + ")";
            columns.push_back({index++, arrow::utf8(), false});
        }
    }
    sql = "SELECT " + projection + from;
    DatabaseInput input;
#ifdef FLOWSQL_AGGREGATE_PROBE
    ++testing::Probe().queries;
#endif
    ARROW_RETURN_NOT_OK(input.Open(source, sql, columns));
    ARROW_RETURN_NOT_OK(Bind(stmt, input.schema, &plan));
    auto next = [&]() -> AggregateBatch {
        ARROW_ASSIGN_OR_RAISE(auto batch, input.Next());
        if (batch && check_storage) ARROW_RETURN_NOT_OK(ValidateStorage(*batch, fields.size()));
        return batch;
    };
    return ComputeAggregation(plan, next, budget_bytes, interrupted);
}
}  // namespace flowsql::scheduler
