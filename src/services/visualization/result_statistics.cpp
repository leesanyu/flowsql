// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "result_statistics.h"
#include <algorithm>
#include <charconv>
#include <iomanip>
#include <map>
#include <sstream>
#include "numeric_display.h"

namespace flowsql::visualization {
using namespace dataset;
namespace {
double Number(const Value& cell) {
    if (cell.IsNull()) throw AccessError("UNSUPPORTED_TYPE", "NULL is not a numeric input", 422);
    const auto type = Get(cell, "type"), text = Get(cell, "value");
    if (type != "int64" && type != "float64" && type != "decimal")
        throw AccessError("UNSUPPORTED_TYPE", "calculation requires numeric typed cells", 422);
    try {
        return DecimalForDisplay(text).value;
    } catch (const QueryFailure&) {
        throw AccessError("UNSUPPORTED_TYPE", "numeric input exceeds safe calculation range", 422);
    }
}
Value Cell(double value, Alloc& a, bool integer = false) {
    if (!std::isfinite(value)) throw AccessError("UNSUPPORTED_TYPE", "calculation overflow", 422);
    Value cell(rapidjson::kObjectType);
    Set(cell, "type", integer ? "int64" : "float64", a);
    std::ostringstream text;
    text << std::setprecision(17) << value;
    Set(cell, "value", text.str(), a);
    return cell;
}
}  // namespace
Json CalculateResult(const Value& input, const Value& calculation,
                     const std::chrono::steady_clock::time_point& deadline) {
    const auto budget = [&] {
        if (std::chrono::steady_clock::now() >= deadline)
            throw AccessError("TIMEOUT", "calculation budget exceeded", 408);
    };
    budget();
    if (Get(input["basis"], "scope") == "analysis_manifest")
        throw AccessError("MANIFEST_NOT_DATA", "calculation requires saved result rows", 422);
    const auto index = [&](const std::string& id) -> size_t {
        for (size_t i = 0; i < input["fields"].Size(); ++i)
            if (Get(input["fields"][i], "field_id") == id) return i;
        throw AccessError("INVALID_FIELD", "calculation field is absent", 422);
    };
    const auto kind = Get(calculation, "kind");
    const auto value_index = index(Get(calculation, "field_id"));
    const auto denominator = kind == "ratio" ? index(Get(calculation, "denominator_field_id")) : 0;
    std::vector<size_t> groups;
    if (calculation.HasMember("group_by"))
        for (const auto& field : calculation["group_by"].GetArray()) groups.push_back(index(Text(field)));
    std::vector<double> bins;
    if (kind == "histogram") {
        for (const auto& v : calculation["boundaries"].GetArray()) {
            const auto number = v.GetDouble();
            if (!std::isfinite(number) || (!bins.empty() && number <= bins.back()))
                throw AccessError("INVALID_REQUEST", "boundaries must be finite and strictly increasing");
            bins.push_back(number);
        }
    }
    Json out(rapidjson::kObjectType);
    auto& a = out.GetAllocator();
    Value fields(rapidjson::kArrayType), rows(rapidjson::kArrayType);
    const auto field = [&](const std::string& id, bool integer = false) {
        for (const auto& existing : input["fields"].GetArray())
            if (Get(existing, "field_id") == id)
                throw AccessError("INVALID_FIELD", "reserved calculation field identity");
        Value f(rapidjson::kObjectType);
        Set(f, "field_id", id, a);
        Set(f, "name", id, a);
        Set(f, "logical_type", "number", a);
        Set(f, "native_type", integer ? "int64" : "float64", a);
        f.AddMember("nullable", true, a);
        fields.PushBack(f, a);
    };
    if (kind == "ratio") {
        fields.CopyFrom(input["fields"], a);
        field("calc.ratio");
        field("calc.row_id", true);
        for (size_t i = 0; i < input["rows"].Size(); ++i) {
            budget();
            const auto& original = input["rows"][i];
            Value row = Copy(original, a);
            if (original[value_index].IsNull() || original[denominator].IsNull())
                row.PushBack(Value(), a);
            else {
                const auto d = Number(original[denominator]);
                const auto n = Number(original[value_index]);
                row.PushBack(d == 0 ? Value() : Cell(n / d, a), a);
            }
            row.PushBack(Cell(i, a, true), a);
            rows.PushBack(row, a);
        }
    } else {
        for (const auto g : groups) fields.PushBack(Copy(input["fields"][g], a), a);
        if (groups.empty()) {
            Value global(rapidjson::kObjectType);
            Set(global, "field_id", "calc.group", a);
            Set(global, "name", "global group", a);
            Set(global, "logical_type", "string", a);
            Set(global, "native_type", "string", a);
            global.AddMember("nullable", false, a);
            fields.PushBack(global, a);
        }
        const std::vector<std::string> names =
            kind == "box"
                ? std::vector<std::string>{"q1",      "median", "q3",           "lower",     "upper",
                                           "outlier", "row_id", "sample_count", "null_count"}
                : std::vector<std::string>{"bin_lower",       "bin_upper",      "count", "sample_count", "null_count",
                                           "underflow_count", "overflow_count", "ratio", "denominator"};
        for (const auto& name : names)
            field("calc." + name, name.find("count") != std::string::npos || name == "row_id" || name == "denominator");
        std::map<std::string, std::vector<size_t>> partitions;
        if (groups.empty()) partitions["[]"] = {};
        for (size_t i = 0; i < input["rows"].Size(); ++i) {
            budget();
            Value key(rapidjson::kArrayType);
            for (const auto g : groups) key.PushBack(Copy(input["rows"][i][g], a), a);
            partitions[Canonical(key)].push_back(i);
        }
        for (const auto& partition : partitions) {
            budget();
            std::vector<std::pair<double, size_t>> values;
            size_t nulls = 0;
            for (const auto i : partition.second) {
                const auto& v = input["rows"][i][value_index];
                if (v.IsNull())
                    ++nulls;
                else
                    values.emplace_back(Number(v), i);
            }
            std::stable_sort(values.begin(), values.end(),
                             [](const auto& x, const auto& y) { return x.first < y.first; });
            const auto row = [&] {
                Value r(rapidjson::kArrayType);
                if (groups.empty()) {
                    Value global(rapidjson::kObjectType);
                    Set(global, "type", "string", a);
                    Set(global, "value", "all", a);
                    r.PushBack(global, a);
                }
                if (!groups.empty())
                    for (const auto g : groups) r.PushBack(Copy(input["rows"][partition.second.front()][g], a), a);
                return r;
            };
            if (kind == "histogram") {
                std::vector<size_t> counts(bins.size() - 1);
                size_t below = 0, above = 0;
                for (const auto& item : values) {
                    if (item.first < bins.front())
                        ++below;
                    else if (item.first > bins.back())
                        ++above;
                    else {
                        auto b = std::upper_bound(bins.begin(), bins.end(), item.first) - bins.begin();
                        ++counts[std::min<size_t>(b - 1, counts.size() - 1)];
                    }
                }
                for (size_t i = 0; i < counts.size(); ++i) {
                    auto r = row();
                    r.PushBack(Cell(bins[i], a), a)
                        .PushBack(Cell(bins[i + 1], a), a)
                        .PushBack(Cell(counts[i], a, true), a)
                        .PushBack(Cell(values.size(), a, true), a)
                        .PushBack(Cell(nulls, a, true), a)
                        .PushBack(Cell(below, a, true), a)
                        .PushBack(Cell(above, a, true), a)
                        .PushBack(values.empty() ? Value() : Cell(double(counts[i]) / values.size(), a), a)
                        .PushBack(Cell(values.size(), a, true), a);
                    rows.PushBack(r, a);
                }
            } else {
                const auto q = [&](double p) {
                    const double h = (values.size() - 1) * p;
                    const auto lo = size_t(h);
                    const auto hi = std::min(lo + 1, values.size() - 1);
                    return values[lo].first + (values[hi].first - values[lo].first) * (h - lo);
                };
                double q1 = 0, median = 0, q3 = 0, lower = 0, upper = 0;
                if (!values.empty()) {
                    q1 = q(.25);
                    median = q(.5);
                    q3 = q(.75);
                    const auto iqr = q3 - q1;
                    lower = std::find_if(values.begin(), values.end(), [&](const auto& v) {
                                return v.first >= q1 - 1.5 * iqr;
                            })->first;
                    upper = std::find_if(values.rbegin(), values.rend(), [&](const auto& v) {
                                return v.first <= q3 + 1.5 * iqr;
                            })->first;
                }
                const auto emit = [&](const std::pair<double, size_t>* outlier) {
                    auto r = row();
                    for (const auto v : {q1, median, q3, lower, upper})
                        r.PushBack(values.empty() ? Value() : Cell(v, a), a);
                    r.PushBack(outlier ? Cell(outlier->first, a) : Value(), a)
                        .PushBack(outlier ? Cell(outlier->second, a, true) : Value(), a)
                        .PushBack(Cell(values.size(), a, true), a)
                        .PushBack(Cell(nulls, a, true), a);
                    rows.PushBack(r, a);
                };
                emit(nullptr);
                for (const auto& v : values)
                    if (v.first < lower || v.first > upper) emit(&v);
            }
            if (rows.Size() > 65536) throw AccessError("RESULT_LIMIT", "calculation output exceeds row budget", 413);
        }
    }
    budget();
    out.AddMember("fields", fields, a).AddMember("rows", rows, a).AddMember("basis", Copy(input["basis"], a), a);
    auto& basis = out["basis"];
    basis.RemoveMember("calculation");
    Value provenance(rapidjson::kObjectType);
    Set(provenance, "input_result_ref", Get(input, "result_ref"), a);
    Set(provenance, "input_content_sha256", Get(input, "content_sha256"), a);
    Set(provenance, "arithmetic", "IEEE754 float64; safe numeric inputs; no domain semantics", a);
    Set(provenance, "algorithm",
        kind == "box"         ? "Hyndman-Fan type 7; observed 1.5 IQR whiskers"
        : kind == "histogram" ? "explicit [lower,upper), final [lower,upper]"
                              : "numerator / explicit row denominator; zero => NULL",
        a);
    provenance.AddMember("parameters", Copy(calculation, a), a)
        .AddMember("input_row_count", input["rows"].Size(), a)
        .AddMember("input_basis", Copy(input["basis"], a), a);
    basis.AddMember("calculation", provenance, a);
    basis.RemoveMember("field_lineage");
    Value lineage(rapidjson::kArrayType);
    for (const auto& output_field : out["fields"].GetArray()) {
        const auto id = Get(output_field, "field_id");
        Value origin(rapidjson::kObjectType);
        Set(origin, "field_id", id, a);
        Set(origin, "input_result_ref", Get(input, "result_ref"), a);
        const auto original = std::find_if(input["fields"].Begin(), input["fields"].End(),
                                           [&](const auto& f) { return Get(f, "field_id") == id; });
        if (original != input["fields"].End()) {
            Set(origin, "input_field_id", id, a);
        } else {
            Set(origin, "calculation", kind, a);
            Value dependencies(rapidjson::kArrayType);
            dependencies.PushBack(Copy(calculation["field_id"], a), a);
            if (kind == "ratio" && Get(calculation, "denominator_field_id") != Get(calculation, "field_id"))
                dependencies.PushBack(Copy(calculation["denominator_field_id"], a), a);
            for (const auto g : groups)
                if (g != value_index) dependencies.PushBack(Copy(input["fields"][g]["field_id"], a), a);
            origin.AddMember("input_field_ids", dependencies, a);
        }
        lineage.PushBack(origin, a);
    }
    basis.AddMember("field_lineage", lineage, a);
    return out;
}
}  // namespace flowsql::visualization
