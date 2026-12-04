// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "correlation.h"
#include "access_store.h"
#include "data_access_plugin.h"

#include <cmath>
#include <optional>
#include <set>
#include <unordered_map>

namespace flowsql::access {
using namespace dataset;
namespace {
void Check(const CorrelationBudget& budget) {
    if (budget.cancelled->load()) throw AccessError("CANCELLED", "correlation cancelled", 409);
    if (std::chrono::steady_clock::now() >= budget.deadline)
        throw AccessError("TIMEOUT", "correlation budget exceeded", 408);
}
size_t FieldIndex(const Value& input, const std::string& id) {
    for (rapidjson::SizeType i = 0; i < input["fields"].Size(); ++i)
        if (Get(input["fields"][i], "field_id") == id) return i;
    throw AccessError("INVALID_FIELD", "correlation field is absent from the input", 422);
}
Value Meaning(const Value& value, Alloc& a) {
    if (value.IsObject()) {
        Value result(rapidjson::kObjectType);
        for (const auto& field : value.GetObject())
            if (field.name != "origin" && field.name != "label")
                result.AddMember(Copy(field.name, a), Meaning(field.value, a), a);
        return result;
    }
    if (value.IsArray()) {
        Value result(rapidjson::kArrayType);
        for (const auto& item : value.GetArray()) result.PushBack(Meaning(item, a), a);
        return result;
    }
    return Copy(value, a);
}
// Unknown semantics remain explicitly unknown; conflicting declared meanings fail.
bool SameSemantics(const Value& left, const Value& right) {
    bool known = false;
    bool incomplete = false;
    for (const char* key : {"unit", "time_semantics"}) {
        const auto declared = [&](const Value& field) -> const Value* {
            if (!field.HasMember("semantics") || !field["semantics"].HasMember(key)) return nullptr;
            const auto& semantic = field["semantics"][key];
            return Get(semantic, "state") == "declared" ? &semantic["value"] : nullptr;
        };
        const auto* lhs = declared(left);
        const auto* rhs = declared(right);
        if (!lhs && !rhs) continue;
        if (!lhs || !rhs) {
            incomplete = true;
            continue;
        }
        Json normalized(rapidjson::kObjectType);
        auto& a = normalized.GetAllocator();
        if (Meaning(*lhs, a) != Meaning(*rhs, a))
            throw AccessError("KEY_SEMANTICS_MISMATCH", "key units or time semantics differ; normalize explicitly",
                              422);
        known = true;
    }
    return known && !incomplete;
}
std::optional<std::string> Key(const Value& row, const std::vector<size_t>& columns) {
    Json key(rapidjson::kArrayType);
    auto& a = key.GetAllocator();
    for (const auto index : columns) {
        const auto& cell = row[index];
        if (cell.IsNull()) return std::nullopt;
        const auto type = Get(cell, "type");
        auto value = Copy(cell, a);
        if (type == "float64") {
            const auto number = std::stod(Get(cell, "value"));
            if (!std::isfinite(number)) throw AccessError("KEY_TYPE_UNSUPPORTED", "non-finite key is unsupported", 422);
            value["value"].SetDouble(number == 0 ? 0 : number);
        } else if (type != "int64" && type != "uint64" && type != "string" && type != "boolean" &&
                   type != "binary_hex") {
            throw AccessError("KEY_TYPE_UNSUPPORTED", "key type requires explicit normalization", 422);
        }
        key.PushBack(value, a);
    }
    return Canonical(key);
}
void CollectSources(const Value& basis, Value& sources, Value& descriptions, std::set<std::string>& seen, Alloc& a) {
    if (basis.HasMember("correlation")) {
        for (const auto& input : basis["correlation"]["inputs"].GetArray())
            CollectSources(input["basis"], sources, descriptions, seen, a);
        return;
    }
    const auto& source = basis["source"];
    if (!seen.insert(Canonical(source["source_ref"])).second) return;
    sources.PushBack(Copy(source["source_ref"], a), a);
    if (source.HasMember("metadata_basis")) {
        Value description(rapidjson::kObjectType);
        description.AddMember("source_ref", Copy(source["source_ref"], a), a);
        description.AddMember("basis", Copy(source["metadata_basis"], a), a);
        descriptions.PushBack(description, a);
    }
}
}  // namespace

Json Correlate(const Value& left, const Value& right, const Value& request, const CorrelationBudget& budget) {
    Check(budget);
    for (const auto* input : {&left, &right}) {
        const auto& basis = (*input)["basis"];
        if (!basis.HasMember("complete") || !basis["complete"].GetBool())
            throw AccessError("CORRELATION_INCOMPLETE",
                              "input completeness is not established; query without truncation", 422);
    }
    const auto input_rows = static_cast<uint64_t>(left["rows"].Size()) + right["rows"].Size();
    const auto input_bytes = static_cast<uint64_t>(Encode(left).size()) + Encode(right).size();
    if (input_rows > budget.max_rows || input_bytes > budget.max_bytes)
        throw AccessError("RESULT_LIMIT", "correlation inputs exceed budget; narrow or aggregate first", 413);
    const auto operation = Required(request, "operation");
    const bool compare = operation == "compare", outer = operation != "inner_join";
    std::vector<size_t> left_keys, right_keys;
    std::set<std::string> used_left, used_right;
    bool known_semantics = true;
    for (const auto& key : request["keys"].GetArray()) {
        const auto l = Required(key, "left_field_id"), r = Required(key, "right_field_id");
        if (!used_left.insert(l).second || !used_right.insert(r).second)
            throw AccessError("INVALID_KEY", "correlation key is repeated", 422);
        const auto li = FieldIndex(left, l), ri = FieldIndex(right, r);
        const auto& lf = left["fields"][li];
        const auto& rf = right["fields"][ri];
        if (Get(lf, "native_type") != Get(rf, "native_type") || Get(lf, "logical_type") != Get(rf, "logical_type"))
            throw AccessError("KEY_TYPE_MISMATCH", "key types differ; normalize explicitly", 422);
        known_semantics = SameSemantics(lf, rf) && known_semantics;
        left_keys.push_back(li);
        right_keys.push_back(ri);
    }
    Json output(rapidjson::kObjectType);
    auto& a = output.GetAllocator();
    Value fields(rapidjson::kArrayType), lineage(rapidjson::kArrayType), inputs(rapidjson::kArrayType);
    std::vector<std::pair<bool, size_t>> projection;
    std::set<std::string> aliases;
    for (const auto& item : request["projection"].GetArray()) {
        const bool from_left = Get(item, "side") == "left";
        const auto& input = from_left ? left : right;
        const auto index = FieldIndex(input, Required(item, "field_id"));
        const auto alias = Required(item, "as");
        if (!aliases.insert(alias).second || (compare && alias == "match_state"))
            throw AccessError("INVALID_FIELD", "projection aliases must be unique", 422);
        const auto id = "f" + std::to_string(fields.Size());
        auto field = Copy(input["fields"][index], a);
        Set(field, "field_id", id, a);
        Set(field, "name", alias, a);
        if (compare || (!from_left && outer)) field["nullable"].SetBool(true);
        fields.PushBack(field, a);
        Value origin(rapidjson::kObjectType);
        Set(origin, "field_id", id, a);
        Set(origin, "input_result_ref", Get(input, "result_ref"), a);
        Set(origin, "input_field_id", Get(item, "field_id"), a);
        Set(origin, "side", from_left ? "left" : "right", a);
        lineage.PushBack(origin, a);
        projection.emplace_back(from_left, index);
    }
    if (compare) {
        auto field = Parse(R"({"name":"match_state","native_type":"string","logical_type":"string","nullable":false})");
        Set(field, "field_id", "f" + std::to_string(fields.Size()), field.GetAllocator());
        fields.PushBack(Copy(field, a), a);
        Value origin(rapidjson::kObjectType);
        Set(origin, "field_id", Get(field, "field_id"), a);
        Set(origin, "calculation", "match_state", a);
        lineage.PushBack(origin, a);
    }
    for (const auto* input : {&left, &right}) {
        Value item(rapidjson::kObjectType);
        Set(item, "result_ref", Get(*input, "result_ref"), a);
        Set(item, "content_sha256", Get(*input, "content_sha256"), a);
        item.AddMember("basis", Copy((*input)["basis"], a), a);
        Value sources(rapidjson::kArrayType), descriptions(rapidjson::kArrayType);
        std::set<std::string> seen;
        CollectSources((*input)["basis"], sources, descriptions, seen, a);
        item.AddMember("source_refs", sources, a).AddMember("description_refs", descriptions, a);
        inputs.PushBack(item, a);
    }
    Value basis(rapidjson::kObjectType), correlation(rapidjson::kObjectType);
    basis.AddMember("complete", true, a);
    Set(basis, "scope", "correlation", a);
    basis.AddMember("field_lineage", lineage, a);
    correlation.AddMember("inputs", inputs, a);
    correlation.AddMember("operation", Copy(request, a), a);
    Set(correlation, "key_semantics", known_semantics ? "declared_compatible" : "unknown", a);
    Value counts(rapidjson::kArrayType);
    counts.PushBack(left["rows"].Size(), a).PushBack(right["rows"].Size(), a);
    correlation.AddMember("input_rows", counts, a);
    correlation.AddMember("complete", true, a);
    basis.AddMember("correlation", correlation, a);
    output.AddMember("fields", fields, a)
        .AddMember("rows", Value(rapidjson::kArrayType), a)
        .AddMember("basis", basis, a);
    uint64_t used_bytes = input_bytes + Encode(output).size();
    if (used_bytes > budget.max_bytes)
        throw AccessError("RESULT_LIMIT", "correlation provenance exceeds byte budget", 413);
    std::unordered_map<std::string, std::vector<size_t>> index;
    for (rapidjson::SizeType i = 0; i < right["rows"].Size(); ++i) {
        Check(budget);
        if (auto key = Key(right["rows"][i], right_keys)) index[*key].push_back(i);
    }
    std::vector<bool> matched(right["rows"].Size(), false);
    uint64_t unmatched_left = 0, unmatched_right = 0;
    const auto emit = [&](const Value* l, const Value* r) {
        Check(budget);
        if (output["rows"].Size() >= budget.max_rows)
            throw AccessError("RESULT_LIMIT", "correlation expansion exceeds row budget; narrow or aggregate first",
                              413);
        Value row(rapidjson::kArrayType);
        for (const auto& [from_left, column] : projection) {
            const auto* source = from_left ? l : r;
            row.PushBack(source ? Copy((*source)[column], a) : Value(), a);
        }
        if (compare) {
            Value state(rapidjson::kObjectType);
            Set(state, "type", "string", a);
            Set(state, "value", !l ? "right_only" : !r ? "left_only" : "both", a);
            row.PushBack(state, a);
        }
        used_bytes += Encode(row).size() + 1;
        if (used_bytes > budget.max_bytes)
            throw AccessError("RESULT_LIMIT", "correlation output exceeds byte budget", 413);
        output["rows"].PushBack(row, a);
    };
    for (const auto& row : left["rows"].GetArray()) {
        Check(budget);
        const auto key = Key(row, left_keys);
        const auto found = key ? index.find(*key) : index.end();
        if (found == index.end()) {
            ++unmatched_left;
            if (outer) emit(&row, nullptr);
        } else {
            for (const auto i : found->second) {
                emit(&row, &right["rows"][i]);
                matched[i] = true;
            }
        }
    }
    for (size_t i = 0; i < matched.size(); ++i)
        if (!matched[i]) {
            ++unmatched_right;
            if (compare) emit(nullptr, &right["rows"][i]);
        }
    auto& provenance = output["basis"]["correlation"];
    Value unmatched(rapidjson::kArrayType);
    unmatched.PushBack(unmatched_left, a).PushBack(unmatched_right, a);
    provenance.AddMember("unmatched_rows", unmatched, a);
    provenance.AddMember("output_rows", output["rows"].Size(), a);
    if (input_bytes + Encode(output).size() > budget.max_bytes)
        throw AccessError("RESULT_LIMIT", "correlation exceeds encoded byte budget", 413);
    Check(budget);
    return output;
}

Json DataAccessPlugin::ComputeCorrelation(const Subject& subject, const Value& request,
                                          const std::shared_ptr<Running>& task) {
    const auto rows = Bound(request, "max_rows", Bound(*subject.policy, "max_rows", 1000, 1, 65536), 1, 65536);
    const auto bytes =
        Bound(request, "max_bytes", Bound(*subject.policy, "max_bytes", 8388608, 1024, 67108864), 1024, 67108864);
    const auto timeout = Bound(request, "timeout_ms", Bound(*subject.policy, "timeout_ms", 5000, 1, 30000), 1, 30000);
    CorrelationBudget budget{rows, bytes, std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout),
                             task->cancelled.get()};
    std::vector<std::string> leases;
    const auto started = Now();
    uint64_t input_rows = 0, input_bytes = 0;
    const auto read = [&](const char* key) {
        Check(budget);
        const auto ref = Required(request, key);
        const auto lease = store_->AcquireLease(subject.principal, ref, timeout + 1000);
        leases.push_back(Get(lease, "lease_id"));
        Json input(rapidjson::kObjectType);
        auto& a = input.GetAllocator();
        input.AddMember("rows", Value(rapidjson::kArrayType), a);
        uint64_t offset = 0, limit = 1000;
        do {
            Check(budget);
            Json page;
            try {
                page = store_->Read(subject.principal, ref, offset, limit, leases.back());
            } catch (const AccessError& error) {
                if (error.code != "RESULT_PAGE_LIMIT" || limit == 1) throw;
                limit = std::max<uint64_t>(1, limit / 2);
                continue;
            }
            if (offset == 0) {
                input_rows += page["total_rows"].GetUint64();
                input_bytes += page["byte_count"].GetUint64();
                if (input_rows > rows || input_bytes > bytes)
                    throw AccessError("RESULT_LIMIT", "correlation inputs exceed budget; narrow or aggregate first",
                                      413);
                for (const char* field : {"fields", "basis", "result_ref", "content_sha256"})
                    input.AddMember(Value(field, a), Copy(page[field], a), a);
            }
            for (const auto& row : page["rows"].GetArray()) input["rows"].PushBack(Copy(row, a), a);
            offset += page["rows"].Size();
            if (!page["has_more"].GetBool()) break;
        } while (true);
        return input;
    };
    std::function<void(const Value&)> authorize = [&](const Value& basis) {
        Check(budget);
        if (basis.HasMember("correlation")) {
            for (const auto& input : basis["correlation"]["inputs"].GetArray()) authorize(input["basis"]);
            return;
        }
        if (!basis.HasMember("source") || !basis.HasMember("source_grant_sha256"))
            throw AccessError("CORRELATION_INCOMPLETE", "source authorization basis is unavailable", 422);
        const auto& original = basis["source"];
        const auto& reference =
            basis.HasMember("observed_source") ? basis["observed_source"]["source_ref"] : original["source_ref"];
        const Value* grant = nullptr;
        for (const auto& candidate : (*subject.policy)["sources"].GetArray())
            if (Canonical(candidate["locator"]) == Canonical(original["locator"])) {
                grant = &candidate;
                break;
            }
        const auto source = grant ? Describe((*grant)["locator"], *grant) : Resolve(subject, reference);
        if (source.id != Get(reference, "source_id") || source.revision != Get(reference, "source_revision"))
            throw AccessError("SOURCE_CHANGED", "correlation input source has changed; query again", 409);
        if (!Permitted(source, "query")) throw AccessError("FORBIDDEN", "input source is no longer queryable", 403);
        if (Hash(Canonical(*source.grant)) != Get(basis, "source_grant_sha256"))
            throw AccessError("POLICY_CHANGED", "input source grant changed; query under the current policy", 403);
    };
    Json output;
    try {
        const auto left = read("left_result_ref"), right = read("right_result_ref");
        authorize(left["basis"]);
        authorize(right["basis"]);
        output = Correlate(left, right, request, budget);
        auto& a = output.GetAllocator();
        Set(output["basis"], "operation_id", task->id, a);
        output["basis"].AddMember("started_at_ms", started, a).AddMember("finished_at_ms", Now(), a);
        if (Encode(left).size() + Encode(right).size() + Encode(output).size() > bytes)
            throw AccessError("RESULT_LIMIT", "correlation output exceeds byte budget", 413);
    } catch (...) {
        for (const auto& lease : leases) store_->ReleaseLease(subject.principal, lease);
        throw;
    }
    for (const auto& lease : leases) store_->ReleaseLease(subject.principal, lease);
    return output;
}
}  // namespace flowsql::access
