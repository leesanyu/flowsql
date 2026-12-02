// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "evidence_service.h"
#include <arrow/api.h>
#include <services/visualization/dataframe_workflow.h>
#include <iomanip>
#include <sstream>
namespace flowsql::workspace {
using namespace dataset;
namespace {
void Check(const arrow::Status& status) {
    if (!status.ok()) throw AccessError("UNSUPPORTED_TYPE", status.ToString(), 422);
}
Json ReadEvidence(const std::string& id, const ArtifactRead& read) {
    Json result;
    uint64_t offset = 0, bytes = 0;
    uint32_t limit = 500;
    while (true) {
        Json args(rapidjson::kObjectType);
        auto& a = args.GetAllocator();
        Set(args, "evidence_id", id, a);
        args.AddMember("offset", offset, a).AddMember("limit", limit, a);
        Json page;
        try {
            page = read("get_evidence", args);
        } catch (const AccessError& e) {
            if (e.code != "RESULT_PAGE_LIMIT" || limit == 1) throw;
            limit = std::max(1U, limit / 2);
            continue;
        }
        bytes += Encode(page).size();
        if (bytes > 8 * 1024 * 1024 || offset + page["rows"].Size() > 10000)
            throw AccessError("RESULT_LIMIT", "只读证据探索限10000行/8MiB，请选择较小证据", 422);
        if (result.IsNull()) {
            result.CopyFrom(page, result.GetAllocator());
            result["rows"].Clear();
        }
        for (const auto& row : page["rows"].GetArray())
            result["rows"].PushBack(Copy(row, result.GetAllocator()), result.GetAllocator());
        offset += page["rows"].Size();
        if (!page["has_more"].GetBool()) break;
    }
    return result;
}
Json Cell(const ExplorationValue& value) {
    Json result(rapidjson::kObjectType);
    auto& a = result.GetAllocator();
    std::string type, text;
    if (std::holds_alternative<std::monostate>(value)) return Json(rapidjson::kNullType);
    if (auto v = std::get_if<int64_t>(&value)) {
        type = "int64";
        text = std::to_string(*v);
    } else if (auto v = std::get_if<double>(&value)) {
        type = "float64";
        std::ostringstream out;
        out << std::setprecision(17) << *v;
        text = out.str();
    } else if (auto v = std::get_if<std::string>(&value)) {
        type = "string";
        text = *v;
    } else if (auto v = std::get_if<ExplorationDecimal>(&value)) {
        type = "decimal";
        text = v->text;
    } else
        throw AccessError("UNSUPPORTED_TYPE", "二进制不能定量绘图", 422);
    Set(result, "type", type, a);
    Set(result, "value", text, a);
    return result;
}
}  // namespace
Json ComputeEvidence(const Value& input, const ArtifactRead& read) {
    if (!input.IsObject() || input.MemberCount() != 2 || !input.HasMember("evidence_id") ||
        !input["evidence_id"].IsString() || !input.HasMember("query") || !input["query"].IsObject())
        throw AccessError("INVALID_REQUEST", "需要evidence_id与query对象");
    auto evidence = ReadEvidence(Get(input, "evidence_id"), read);
    std::vector<std::shared_ptr<arrow::Field>> schema;
    std::vector<std::shared_ptr<arrow::Array>> arrays;
    std::vector<visualization::Field> fields;
    for (rapidjson::SizeType c = 0; c < evidence["fields"].Size(); ++c) {
        const auto& field = evidence["fields"][c];
        std::string cell_type;
        int scale = 0;
        for (const auto& row : evidence["rows"].GetArray()) {
            if (row[c].IsNull()) continue;
            const auto type = Get(row[c], "type");
            if (!cell_type.empty() && cell_type != type)
                throw AccessError("UNSUPPORTED_TYPE", "混合类型列不能计算", 422);
            cell_type = type;
            if (type == "decimal") {
                const auto text = Get(row[c], "value");
                const auto dot = text.find('.');
                if (dot != std::string::npos) scale = std::max(scale, int(text.size() - dot - 1));
            }
        }
        if (cell_type.empty()) cell_type = Get(field, "logical_type") == "number" ? "float64" : "string";
        auto type = cell_type == "int64"     ? arrow::int64()
                    : cell_type == "float64" ? arrow::float64()
                    : cell_type == "decimal" ? arrow::decimal128(38, scale)
                                             : arrow::utf8();
        if (!cell_type.empty() && cell_type != "int64" && cell_type != "float64" && cell_type != "decimal" &&
            cell_type != "string")
            throw AccessError("UNSUPPORTED_TYPE", "当前只读探索支持数值、文本与NULL", 422);
        std::unique_ptr<arrow::ArrayBuilder> builder;
        Check(arrow::MakeBuilder(arrow::default_memory_pool(), type, &builder));
        for (const auto& row : evidence["rows"].GetArray()) {
            if (row[c].IsNull()) {
                Check(builder->AppendNull());
                continue;
            }
            if (cell_type == "decimal") {
                arrow::Decimal128 decimal;
                int32_t precision = 0, original_scale = 0;
                Check(arrow::Decimal128::FromString(Get(row[c], "value"), &decimal, &precision, &original_scale));
                if (precision + scale - original_scale > 38)
                    throw AccessError("UNSUPPORTED_TYPE", "小数精度超过现有引擎38位上限", 422);
                const auto rescaled = decimal.Rescale(original_scale, scale);
                Check(rescaled.status());
                Check(builder->AppendScalar(arrow::Decimal128Scalar(*rescaled, type)));
                continue;
            }
            auto scalar = arrow::Scalar::Parse(type, Get(row[c], "value"));
            Check(scalar.status());
            Check(builder->AppendScalar(**scalar));
        }
        std::shared_ptr<arrow::Array> array;
        Check(builder->Finish(&array));
        arrays.push_back(array);
        const auto id = Get(field, "field_id"), name = Get(field, "name");
        schema.push_back(arrow::field(name, type));
        fields.push_back(
            {id, name, cell_type == "string" || cell_type.empty() ? "string" : "number", type->ToString(), true});
    }
    const auto batch = arrow::RecordBatch::Make(arrow::schema(schema), evidence["rows"].Size(), arrays);
    const auto computed =
        visualization::ExecuteDataFrameWorkflow(batch, fields, input["query"], "complete", 10000, 8 << 20,
                                                std::chrono::steady_clock::now() + std::chrono::seconds(10), nullptr);
    Json output(rapidjson::kObjectType);
    auto& a = output.GetAllocator();
    Value ids(rapidjson::kArrayType);
    ids.PushBack(Value(Get(evidence, "evidence_id").c_str(), a), a);
    output.AddMember("input_evidence_ids", ids, a);
    Set(output, "content_sha256", Get(evidence, "content_sha256"), a);
    Set(output, "evidence_id", Get(evidence, "evidence_id"), a);
    output.AddMember("basis", Copy(evidence["basis"], a), a);
    output.AddMember("query", Copy(input["query"], a), a);
    Value columns(rapidjson::kArrayType), rows(rapidjson::kArrayType);
    for (const auto& field : computed.fields) {
        Value item(rapidjson::kObjectType);
        Set(item, "field_id", field.id, a);
        Set(item, "name", field.name, a);
        Set(item, "logical_type", field.type, a);
        Set(item, "native_type", field.native_type, a);
        item.AddMember("nullable", field.nullable, a);
        columns.PushBack(item, a);
    }
    for (const auto& row : computed.rows) {
        Value cells(rapidjson::kArrayType);
        for (const auto& value : row) cells.PushBack(Copy(Cell(value), a), a);
        rows.PushBack(cells, a);
    }
    output.AddMember("fields", columns, a).AddMember("rows", rows, a).AddMember("total_rows", computed.rows.size(), a);
    return output;
}
Json BindSelection(const Value& input, const ArtifactRead& read) {
    if (!input.IsObject() || input.MemberCount() != 1 || !input.HasMember("selection_id") ||
        !input["selection_id"].IsString())
        throw AccessError("INVALID_REQUEST", "需要selection_id");
    auto selection = read("get_selection", input);
    auto evidence = ReadEvidence(Get(selection, "evidence_id"), read);
    const auto& basis = evidence["basis"];
    if (!basis.HasMember("source") || !basis["source"].HasMember("description"))
        throw AccessError("SELECTION_UNMAPPABLE", "派生证据不能自动映射原始字段，请保留为历史证据", 422);
    const auto& source = basis["source"];
    std::vector<std::pair<std::string, size_t>> mapped;
    for (size_t i = 0; i < selection["fields"].Size(); ++i) {
        const std::string id = selection["fields"][i].GetString();
        const Value* saved = nullptr;
        for (const auto& field : evidence["fields"].GetArray())
            if (Get(field, "field_id") == id) saved = &field;
        if (!saved) continue;
        // Only raw fields or aggregate group keys retain original identity.
        bool raw = false;
        for (const auto& step : basis["effective_workflow"]["workflow"].GetArray()) {
            if (Get(step, "type") != "view") continue;
            for (const auto& query : step["query"].GetArray()) {
                const char* key = Get(query, "op") == "raw" ? "fields" : "groupBy";
                if (query.HasMember(key))
                    for (const auto& f : query[key].GetArray())
                        if (f.IsString() && id == f.GetString()) raw = true;
            }
        }
        if (!raw) continue;
        for (const auto& field : source["description"]["fields"].GetArray())
            if (Get(field, "field_id") == id && Get(field, "name") == Get(*saved, "name")) mapped.emplace_back(id, i);
    }
    if (mapped.empty()) throw AccessError("SELECTION_UNMAPPABLE", "选区没有可验证的原始字段，不能扩大调查", 422);
    Json result(rapidjson::kObjectType);
    auto& a = result.GetAllocator();
    result.AddMember("source_ref", Copy(source["source_ref"], a), a);
    for (const auto* key : {"selection_id", "evidence_id", "report_id"}) Set(result, key, Get(selection, key), a);
    Value arms(rapidjson::kArrayType);
    const size_t width = selection["fields"].Size();
    for (size_t offset = 0; offset < selection["values"].Size(); offset += width) {
        Value conjunction(rapidjson::kObjectType), filters(rapidjson::kArrayType);

        Set(conjunction, "op", "and", a);
        for (const auto& [field, index] : mapped) {
            const auto& cell = selection["values"][offset + index];
            Value filter(rapidjson::kObjectType), rule(rapidjson::kObjectType);
            Set(filter, "fid", field, a);
            Set(rule, "type", cell.IsNull() ? "is null" : "comparison", a);
            if (!cell.IsNull()) Set(rule, "op", "eq", a);
            if (!cell.IsNull()) Set(rule, "value", Get(cell, "value"), a);
            filter.AddMember("rule", rule, a);
            filters.PushBack(filter, a);
        }
        conjunction.AddMember("filters", filters, a);
        arms.PushBack(conjunction, a);
    }
    Value disjunction(rapidjson::kObjectType), filters(rapidjson::kArrayType);

    Set(disjunction, "op", "or", a);
    disjunction.AddMember("filters", arms, a);
    filters.PushBack(disjunction, a);
    result.AddMember("filters", filters, a);
    return result;
}
}  // namespace flowsql::workspace
