// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/util/byte_size.h>
#include <framework/interfaces/itask_result_store.h>
#include <charconv>
#include <cmath>
#include <common/channel_dataset.hpp>
#include <map>
#include <set>

namespace flowsql::task_results {
using namespace dataset;
inline bool Identifier(const std::string& id) {
    return !id.empty() && id.size() <= 80 &&
           id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
               std::string::npos;
}
inline void Require(bool condition, const std::string& message) {
    if (!condition) throw std::invalid_argument(message);
}
inline void Keys(const Value& value, const std::set<std::string>& allowed) {
    Require(value.IsObject(), "object required");
    std::set<std::string> seen;
    for (const auto& member : value.GetObject()) {
        Require(seen.insert(Text(member.name)).second, "duplicate member: " + Text(member.name));
        Require(allowed.count(Text(member.name)), "unknown member: " + Text(member.name));
    }
}
inline Json Parse(const std::string& text, bool array = false) {
    Json value;
    if (text.size() <= 1024 * 1024 && JsonNestingWithin(text, 32)) value.Parse(text.c_str());
    Require(array ? value.IsArray() : value.IsObject(), "invalid analysis JSON");
    return value;
}
inline std::map<std::string, std::shared_ptr<arrow::Table>> Tables(const TaskResultPublish& request) {
    Require(Identifier(request.execution_id), "invalid execution identity");
    Require(request.primary != nullptr, "primary table required");
    std::map<std::string, std::shared_ptr<arrow::Table>> tables{{"primary", request.primary}};
    Require(request.analysis.auxiliary.size() <= 32, "too many datasets");
    for (const auto& data : request.analysis.auxiliary) {
        Require(Identifier(data.dataset_id) && data.table, "invalid auxiliary dataset");
        Require(tables.emplace(data.dataset_id, data.table).second, "duplicate dataset identity");
    }
    for (const auto& [id, table] : tables) {
        Require(table->ValidateFull().ok(), "invalid Arrow table");
        Require(table->num_columns() <= 256, "too many fields");
    }
    return tables;
}
inline int FieldIndex(const arrow::Table& table, const std::string& field) {
    for (int i = 0; i < table.num_columns(); ++i)
        if (field == "f" + std::to_string(i)) return i;
    throw std::invalid_argument("unknown field identity: " + field);
}
inline void FilterCell(const Value& cell, const arrow::DataType& type) {
    if (cell.IsNull()) return;
    Keys(cell, {"type", "value"});
    Require(cell.HasMember("value") && cell["value"].IsString(), "typed filter cell required");
    const auto tag = Get(cell, "type"), text = Get(cell, "value");
    std::string expected = "string";
    if (arrow::is_integer(type.id())) expected = type.id() == arrow::Type::UINT64 ? "decimal" : "int64";
    if (arrow::is_floating(type.id())) expected = "float64";
    if (arrow::is_decimal(type.id())) expected = "decimal";
    if (arrow::is_binary_like(type.id()) && type.id() != arrow::Type::STRING && type.id() != arrow::Type::LARGE_STRING)
        expected = "binary_hex";
    Require(tag == expected, "filter cell type differs from field type");
    if (tag == "int64") {
        int64_t value;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        Require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(), "invalid integer filter cell");
    } else if (tag == "float64" || tag == "decimal") {
        double value;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        Require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::isfinite(value),
                "invalid numeric filter cell");
    } else if (type.id() == arrow::Type::BOOL) {
        Require(text == "true" || text == "false", "invalid boolean filter cell");
    } else if (tag == "binary_hex") {
        Require(text.size() % 2 == 0 && text.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos,
                "invalid binary filter cell");
    }
}
inline void ValidateSample(const Value& sample) {
    Keys(sample, {"method", "seed", "total", "displayed"});
    Require(!Get(sample, "method").empty(), "sampling method required");
    for (const auto* key : {"seed", "total", "displayed"})
        Require(sample.HasMember(key) && sample[key].IsUint64(), "invalid sampling metadata");
    Require(sample["displayed"].GetUint64() <= sample["total"].GetUint64(), "sampling count exceeds population");
}
inline void ValidateViews(const Value& views, const std::map<std::string, std::shared_ptr<arrow::Table>>& tables) {
    Require(views.IsArray() && views.Size() <= 32, "invalid views");
    const std::map<std::string, std::set<std::string>> roles = {
        {"table", {}},
        {"text", {}},
        {"bar", {"x", "y", "series"}},
        {"line", {"x", "y", "series", "order"}},
        {"scatter", {"x", "y", "series", "row_id"}},
        {"heatmap", {"x", "y", "value"}},
        {"histogram", {"lower", "upper", "count", "series"}},
        {"box", {"x", "lower", "q1", "median", "q3", "upper", "outlier", "row_id"}},
        {"tree", {"node", "parent", "label", "count", "summary"}}};
    const std::map<std::string, std::set<std::string>> required = {
        {"bar", {"x", "y"}},
        {"line", {"x", "y"}},
        {"scatter", {"x", "y"}},
        {"heatmap", {"x", "y", "value"}},
        {"histogram", {"lower", "upper", "count"}},
        {"box", {"x", "lower", "q1", "median", "q3", "upper"}},
        {"tree", {"node", "parent", "label", "count"}}};
    std::set<std::string> ids;
    std::map<std::string, const Value*> by_id;
    for (const auto& view : views.GetArray()) {
        Keys(view, {"view_id", "kind", "title", "dataset_id", "mapping", "description", "options", "selection",
                    "filters", "controls", "drilldown"});
        Require(Identifier(Get(view, "view_id")) && ids.insert(Get(view, "view_id")).second, "invalid view identity");
        by_id.emplace(Get(view, "view_id"), &view);
        const auto kind = Get(view, "kind"), id = Get(view, "dataset_id");
        Require(roles.count(kind) && tables.count(id), "unknown view kind or dataset");
        Require(view.HasMember("mapping") && view["mapping"].IsObject(), "mapping required");
        const auto& mapping = view["mapping"];
        Keys(mapping, roles.at(kind));
        if (required.count(kind))
            for (const auto& role : required.at(kind))
                Require(mapping.HasMember(role.c_str()), "missing mapping: " + role);
        for (const auto& member : mapping.GetObject()) {
            Require(member.value.IsString(), "field identity required");
            FieldIndex(*tables.at(id), Text(member.value));
        }
        for (const auto* key : {"title", "description"})
            if (view.HasMember(key)) Require(view[key].IsString(), "view text must be string");
        const auto& table = *tables.at(id);
        if (view.HasMember("filters")) {
            const auto& filters = view["filters"];
            Require(filters.IsArray() && filters.Size() <= 8, "invalid view filters");
            std::set<std::string> fields;
            for (const auto& filter : filters.GetArray()) {
                Keys(filter, {"field_id", "op", "value"});
                const auto field = Get(filter, "field_id");
                Require(fields.insert(field).second && Get(filter, "op") == "eq" && filter.HasMember("value"),
                        "invalid or repeated view filter");
                FilterCell(filter["value"], *table.field(FieldIndex(table, field))->type());
            }
        }
        if (view.HasMember("controls")) {
            const auto& controls = view["controls"];
            Require(controls.IsArray() && controls.Size() <= 8, "invalid view controls");
            std::set<std::string> controls_seen, bindings_seen;
            for (const auto& control : controls.GetArray()) {
                const auto control_kind = Get(control, "kind");
                Require(control_kind == "mapping" || control_kind == "filter", "invalid control kind");
                Keys(control, {"control_id", "kind", "label", "default", "options",
                               control_kind == "mapping" ? "role" : "field_id"});
                Require(Identifier(Get(control, "control_id")) &&
                            controls_seen.insert(Get(control, "control_id")).second && !Get(control, "label").empty(),
                        "invalid control identity or label");
                const auto binding = Get(control, control_kind == "mapping" ? "role" : "field_id");
                Require(bindings_seen.insert(control_kind + ":" + binding).second, "duplicate control binding");
                if (control_kind == "mapping") {
                    Require(std::set<std::string>{"x", "y", "series", "value", "count"}.count(binding) &&
                                roles.at(kind).count(binding),
                            "invalid mapping control role");
                } else {
                    FieldIndex(table, binding);
                }
                Require(control.HasMember("options") && control["options"].IsArray() && !control["options"].Empty() &&
                            control["options"].Size() <= 64 && control.HasMember("default") &&
                            control["default"].IsUint() && control["default"].GetUint() < control["options"].Size(),
                        "invalid control options/default");
                for (const auto& option : control["options"].GetArray()) {
                    Keys(option, {"label", "value", "sample", "x_label", "y_label"});
                    for (const auto* axis : {"x_label", "y_label"})
                        if (option.HasMember(axis))
                            Require(option[axis].IsString() && option[axis].GetStringLength() > 0,
                                    "invalid control axis label");
                    Require(!Get(option, "label").empty() && option.HasMember("value"), "invalid control option");
                    if (control_kind == "mapping") {
                        Require(option["value"].IsString(), "mapping option must name a field");
                        FieldIndex(table, Text(option["value"]));
                    } else {
                        FilterCell(option["value"], *table.field(FieldIndex(table, binding))->type());
                    }
                    if (option.HasMember("sample")) ValidateSample(option["sample"]);
                }
            }
        }
        if (view.HasMember("options")) {
            const auto& options = view["options"];
            Keys(options, {"x_type", "x_label", "y_label", "unit", "color_min", "color_max", "reference_lines",
                           "sample", "x_min", "x_max", "y_min", "y_max", "line_step", "time_unit", "timezone"});
            for (const auto* key : {"x_type", "x_label", "y_label", "unit", "line_step", "time_unit", "timezone"})
                if (options.HasMember(key)) Require(options[key].IsString(), "invalid axis option");
            if (options.HasMember("x_type"))
                Require(Get(options, "x_type") == "value" || Get(options, "x_type") == "category" ||
                            Get(options, "x_type") == "time",
                        "invalid axis type");
            if (options.HasMember("line_step"))
                Require(kind == "line" && Get(options, "line_step") == "start", "invalid line step");
            for (const auto* key : {"color_min", "color_max", "x_min", "x_max", "y_min", "y_max"})
                if (options.HasMember(key)) Require(options[key].IsNumber(), "invalid numeric option");
            for (const auto* axis : {"x", "y"}) {
                const auto low = std::string(axis) + "_min", high = std::string(axis) + "_max";
                if (options.HasMember(low.c_str()) && options.HasMember(high.c_str()))
                    Require(options[low.c_str()].GetDouble() < options[high.c_str()].GetDouble(), "invalid axis range");
            }
            if (Get(options, "x_type") == "time") {
                Require(mapping.HasMember("x") && !Get(options, "timezone").empty(), "time mapping needs timezone");
                const auto type = table.field(FieldIndex(table, Get(mapping, "x")))->type();
                std::string unit;
                if (type->id() == arrow::Type::TIMESTAMP) {
                    const auto actual = static_cast<const arrow::TimestampType&>(*type).unit();
                    unit = actual == arrow::TimeUnit::SECOND  ? "s"
                           : actual == arrow::TimeUnit::MILLI ? "ms"
                           : actual == arrow::TimeUnit::MICRO ? "us"
                                                              : "ns";
                } else if (type->id() == arrow::Type::DATE32) {
                    unit = "date32";
                } else if (type->id() == arrow::Type::DATE64) {
                    unit = "date64";
                }
                Require(!unit.empty() && Get(options, "time_unit") == unit, "time unit differs from Arrow field");
            }
            if (options.HasMember("reference_lines")) {
                Require(options["reference_lines"].IsArray() && options["reference_lines"].Size() <= 16,
                        "invalid reference lines");
                for (const auto& line : options["reference_lines"].GetArray()) {
                    Keys(line, {"axis", "value", "label", "diagonal"});
                    Require(Get(line, "axis") == "x" || Get(line, "axis") == "y", "invalid line axis");
                    Require(line.HasMember("value") && line["value"].IsNumber(), "invalid line value");
                    if (line.HasMember("label")) Require(line["label"].IsString(), "invalid line label");
                    if (line.HasMember("diagonal")) Require(line["diagonal"].IsBool(), "invalid diagonal line");
                }
            }
            if (options.HasMember("sample")) {
                ValidateSample(options["sample"]);
            }
        }
        if (view.HasMember("selection")) {
            const auto& selection = view["selection"];
            Keys(selection, {"dataset_id", "source_field", "target_field", "additional_matches", "lookup"});
            const auto target = Get(selection, "dataset_id");
            Require(tables.count(target), "unknown selection dataset");
            const auto match = [&](const Value& pair) {
                const auto source_field = table.field(FieldIndex(table, Get(pair, "source_field")));
                const auto target_field =
                    tables.at(target)->field(FieldIndex(*tables.at(target), Get(pair, "target_field")));
                Require(source_field->type()->Equals(target_field->type()), "selection field types differ");
            };
            match(selection);
            if (selection.HasMember("additional_matches")) {
                const auto& matches = selection["additional_matches"];
                Require(matches.IsArray() && matches.Size() <= 7, "invalid additional selection matches");
                for (const auto& pair : matches.GetArray()) {
                    Keys(pair, {"source_field", "target_field"});
                    match(pair);
                }
            }
            if (selection.HasMember("lookup")) {
                const auto& lookup = selection["lookup"];
                Keys(lookup, {"dataset_id", "source_field", "target_field"});
                const auto destination = Get(lookup, "dataset_id");
                Require(tables.count(destination), "unknown lookup dataset");
                const auto source_field =
                    tables.at(target)->field(FieldIndex(*tables.at(target), Get(lookup, "source_field")));
                const auto target_field =
                    tables.at(destination)->field(FieldIndex(*tables.at(destination), Get(lookup, "target_field")));
                Require(source_field->type()->Equals(target_field->type()), "lookup field types differ");
            }
        }
    }
    for (const auto& view : views.GetArray()) {
        if (!view.HasMember("drilldown")) continue;
        const auto& drilldown = view["drilldown"];
        Keys(drilldown, {"view_id", "x_field", "y_field"});
        const auto target = by_id.find(Get(drilldown, "view_id"));
        Require(Get(view, "kind") == "heatmap" && target != by_id.end() && Get(*target->second, "kind") == "scatter",
                "drilldown must target a declared scatter view");
        const auto& source = *tables.at(Get(view, "dataset_id"));
        const auto& destination = *tables.at(Get(*target->second, "dataset_id"));
        for (const auto* key : {"x_field", "y_field"}) {
            const auto column = source.column(FieldIndex(source, Get(drilldown, key)));
            Require(column->type()->id() == arrow::Type::STRING || column->type()->id() == arrow::Type::LARGE_STRING,
                    "drilldown binding must contain field identities");
            for (int64_t row = 0; row < column->length(); ++row) {
                const auto scalar = column->GetScalar(row);
                Require(scalar.ok() && (*scalar)->is_valid, "invalid drilldown field identity");
                FieldIndex(destination, (*scalar)->ToString());
            }
        }
    }
}
inline uint64_t Validate(const TaskResultPublish& request, uint64_t max_bytes) {
    const auto tables = Tables(request);
    Parse(request.context_json);
    Parse(request.analysis.basis_json);
    const auto views = Parse(request.analysis.views_json, true);
    ValidateViews(views, tables);
    uint64_t bytes =
        request.context_json.size() + request.analysis.basis_json.size() + request.analysis.views_json.size();
    for (const auto& [id, table] : tables) bytes += arrow::util::TotalBufferSize(*table);
    Require(bytes <= max_bytes, "RESULT_LIMIT: snapshot budget exceeded");
    return bytes;
}
}  // namespace flowsql::task_results
