// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "display_validation.h"
#include <cmath>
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
    const auto calculation = basis.HasMember("calculation") ? Get(basis["calculation"]["parameters"], "kind") : "";
    if ((kind == "box" && calculation != "box") || (kind == "histogram" && calculation != "histogram") ||
        ((mapping.HasMember("ratio") ||
          (kind == "stack" && block.HasMember("options") && block["options"].HasMember("normalized") &&
           block["options"]["normalized"].GetBool())) &&
         calculation != "ratio" && calculation != "histogram"))
        throw AccessError("INVALID_CHART", "chart requires a registered F1 calculation and parameters");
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
