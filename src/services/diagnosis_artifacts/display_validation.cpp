// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "display_validation.h"
#include <cmath>
#include <map>
#include <set>

namespace flowsql::artifacts {
using namespace dataset;
void ValidateDisplay(const Value& block, const Value& evidence) {
    const auto kind = Get(block, "kind");
    if (kind == "table") return;
    const auto& mapping = block["mapping"];
    const auto index = [&](const std::string& id) -> size_t {
        for (size_t i = 0; i < evidence["fields"].Size(); ++i)
            if (Get(evidence["fields"][i], "field_id") == id) return i;
        throw AccessError("INVALID_FIELD", "display field is absent");
    };
    const auto number = [&](const Value& c) -> long double {
        const auto type = Get(c, "type");
        if (type != "int64" && type != "float64" && type != "decimal")
            throw AccessError("INVALID_CHART", "numeric mapping has nonnumeric cells");
        try {
            return std::stold(Get(c, "value"));
        } catch (const std::out_of_range&) {
            throw AccessError("INVALID_CHART", "numeric cell cannot be drawn");
        }
    };
    std::set<std::string> numeric;
    if (kind == "line" || kind == "bar" || kind == "scatter") numeric.insert("y");
    if (kind == "scatter") numeric.insert("x");
    if (kind == "line" && block.HasMember("options") && Get(block["options"], "x_type") == "value") numeric.insert("x");
    if (kind == "tree") numeric.insert("count");
    if (kind == "pie" || kind == "stack" || kind == "heatmap") numeric.insert("value");
    if (kind == "histogram") numeric.insert({"lower", "upper", "count"});
    if (kind == "box") numeric.insert({"q1", "median", "q3", "lower", "upper", "outlier"});
    for (const auto* key : {"ratio", "denominator"})
        if (mapping.HasMember(key)) numeric.insert(key);
    for (const auto& role : numeric)
        if (mapping.HasMember(role.c_str())) {
            const auto col = index(Get(mapping, role.c_str()));
            if (Get(evidence["fields"][col], "logical_type") != "number")
                throw AccessError("INVALID_CHART", "numeric mapping requires numeric field metadata");
            for (const auto& row : evidence["rows"].GetArray())
                if (!row[col].IsNull()) {
                    const auto n = number(row[col]);
                    if (!std::isfinite(n)) throw AccessError("INVALID_CHART", "nonfinite plot value");
                    if ((kind == "pie" || role == "count") && n < 0)
                        throw AccessError("INVALID_CHART", "pie weights and frequencies must be nonnegative");
                }
        }
    const auto& basis = evidence["basis"];
    bool operator_view = false;
    if (basis.HasMember("operator_execution")) {
        const auto& execution = basis["operator_execution"];
        if (!execution.IsObject() || Get(execution, "content_sha256").empty() || !execution.HasMember("views"))
            throw AccessError("INVALID_CHART", "operator execution identity is missing");
        for (const auto& view : execution["views"].GetArray()) {
            if (Get(view, "kind") != kind || Get(view, "dataset_id") != Get(basis, "dataset_id")) continue;
            Json mapped;
            mapped.CopyFrom(view["mapping"], mapped.GetAllocator());
            if (kind == "box" && mapped.HasMember("x")) {
                Set(mapped, "group", Get(mapped, "x"), mapped.GetAllocator());
                mapped.RemoveMember("x");
            }
            if (Canonical(mapped) == Canonical(mapping)) operator_view = true;
        }
    }
    const auto calculation = basis.HasMember("calculation") ? Get(basis["calculation"]["parameters"], "kind") : "";
    if ((kind == "box" && calculation != "box" && !operator_view) ||
        (kind == "histogram" && calculation != "histogram" && !operator_view) ||
        ((mapping.HasMember("ratio") ||
          (kind == "stack" && block.HasMember("options") && block["options"].HasMember("normalized") &&
           block["options"]["normalized"].GetBool())) &&
         calculation != "ratio" && calculation != "histogram"))
        throw AccessError("INVALID_CHART", "chart requires a registered calculation or a bound operator view");
    if (kind == "tree") {
        std::map<std::string, std::string> parents;
        for (const auto& row : evidence["rows"].GetArray()) {
            const auto& node = row[index(Get(mapping, "node"))];
            const auto& parent = row[index(Get(mapping, "parent"))];
            if (node.IsNull() || !parents.emplace(Canonical(node), parent.IsNull() ? "" : Canonical(parent)).second)
                throw AccessError("INVALID_CHART", "tree node identity is empty or duplicated");
        }
        for (const auto& [node, parent] : parents) {
            auto current = node;
            std::set<std::string> visited;
            while (!current.empty()) {
                if (!visited.insert(current).second || visited.size() > 128 || !parents.count(current))
                    throw AccessError("INVALID_CHART", "tree parent is missing, cyclic or exceeds depth budget");
                current = parents.at(current);
            }
        }
    }
    if (mapping.HasMember("ratio") && !mapping.HasMember("denominator"))
        throw AccessError("INVALID_CHART", "ratio requires explicit denominator mapping");
    if (kind == "stack" && block.HasMember("options") && block["options"].HasMember("normalized") &&
        block["options"]["normalized"].GetBool() && !mapping.HasMember("ratio"))
        throw AccessError("INVALID_CHART", "normalized stack requires saved ratios");
    std::set<std::string> coordinates;
    for (const auto& row : evidence["rows"].GetArray()) {
        Json temporary;
        auto& a = temporary.GetAllocator();
        Value key(rapidjson::kArrayType);
        if (kind == "heatmap" || kind == "line" || kind == "bar" || kind == "stack" || kind == "pie" ||
            kind == "histogram") {
            for (const auto* role : kind == "heatmap"     ? std::vector<const char*>{"x", "y"}
                                    : kind == "pie"       ? std::vector<const char*>{"category"}
                                    : kind == "histogram" ? std::vector<const char*>{"lower", "upper", "series"}
                                                          : std::vector<const char*>{"x", "series"})
                if (mapping.HasMember(role)) key.PushBack(Copy(row[index(Get(mapping, role))], a), a);
            if (!coordinates.insert(Canonical(key)).second)
                throw AccessError("INVALID_CHART", "duplicate coordinates cannot be implicitly aggregated");
        }
        if (kind == "histogram" &&
            number(row[index(Get(mapping, "lower"))]) >= number(row[index(Get(mapping, "upper"))]))
            throw AccessError("INVALID_CHART", "invalid histogram bin boundaries");
        if (kind == "box") {
            long double previous = 0;
            bool first = true;
            for (const auto* role : {"lower", "q1", "median", "q3", "upper"}) {
                const auto& cell = row[index(Get(mapping, role))];
                if (cell.IsNull()) continue;
                const auto n = number(cell);
                if (!first && n < previous) throw AccessError("INVALID_CHART", "box summary is not ordered");
                previous = n;
                first = false;
            }
        }
    }
}
}  // namespace flowsql::artifacts
