// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/util/byte_size.h>
#include <framework/interfaces/itask_result_store.h>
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
inline void ValidateViews(const Value& views, const std::map<std::string, std::shared_ptr<arrow::Table>>& tables) {
    Require(views.IsArray() && views.Size() <= 32, "invalid views");
    const std::map<std::string, std::set<std::string>> roles = {
        {"table", {}},
        {"text", {}},
        {"bar", {"x", "y", "series"}},
        {"line", {"x", "y", "series"}},
        {"scatter", {"x", "y", "series", "row_id"}},
        {"heatmap", {"x", "y", "value"}},
        {"histogram", {"lower", "upper", "count", "series"}},
        {"box", {"x", "lower", "q1", "median", "q3", "upper", "outlier"}},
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
    for (const auto& view : views.GetArray()) {
        Keys(view, {"view_id", "kind", "title", "dataset_id", "mapping", "description", "options", "selection"});
        Require(Identifier(Get(view, "view_id")) && ids.insert(Get(view, "view_id")).second, "invalid view identity");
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
        if (view.HasMember("options")) {
            const auto& options = view["options"];
            Keys(options,
                 {"x_type", "x_label", "y_label", "unit", "color_min", "color_max", "reference_lines", "sample"});
            for (const auto* key : {"x_type", "x_label", "y_label", "unit"})
                if (options.HasMember(key)) Require(options[key].IsString(), "invalid axis option");
            if (options.HasMember("x_type"))
                Require(Get(options, "x_type") == "value" || Get(options, "x_type") == "category", "invalid axis type");
            for (const auto* key : {"color_min", "color_max"})
                if (options.HasMember(key)) Require(options[key].IsNumber(), "invalid numeric option");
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
                const auto& sample = options["sample"];
                Keys(sample, {"method", "seed", "total", "displayed"});
                Require(!Get(sample, "method").empty(), "sampling method required");
                for (const auto* key : {"seed", "total", "displayed"})
                    Require(sample.HasMember(key) && sample[key].IsUint64(), "invalid sampling metadata");
            }
        }
        if (view.HasMember("selection")) {
            const auto& selection = view["selection"];
            Keys(selection, {"dataset_id", "source_field", "target_field"});
            const auto target = Get(selection, "dataset_id");
            Require(tables.count(target), "unknown selection dataset");
            FieldIndex(*tables.at(id), Get(selection, "source_field"));
            FieldIndex(*tables.at(target), Get(selection, "target_field"));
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
