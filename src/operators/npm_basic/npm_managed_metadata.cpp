// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <common/iplugin.h>
#include <framework/interfaces/imanaged_dataset.h>
#include <charconv>
#include <unordered_map>
#include "npm_published_adapter.h"
#include "npm_storage_types.h"

namespace flowsql::npm {
namespace {
class CanonicalReader {
 public:
    explicit CanonicalReader(std::string_view text) : text_(text) {}
    bool Take(std::string_view expected) {
        if (text_.substr(0, expected.size()) != expected) return false;
        text_.remove_prefix(expected.size());
        return true;
    }
    bool Number(size_t* output, char separator) {
        const auto result = std::from_chars(text_.data(), text_.data() + text_.size(), *output);
        if (result.ec != std::errc() || result.ptr == text_.data() + text_.size() || *result.ptr != separator)
            return false;
        text_.remove_prefix(result.ptr - text_.data() + 1);
        return true;
    }
    bool String(std::string* output) {
        size_t size = 0;
        if (!Number(&size, ':') || size > text_.size()) return false;
        output->assign(text_.substr(0, size));
        text_.remove_prefix(size);
        return true;
    }
    bool Metadata(std::shared_ptr<arrow::KeyValueMetadata>* output) {
        size_t count = 0;
        if (!Number(&count, ':') || count > text_.size()) return false;
        std::vector<std::string> keys, values;
        for (size_t i = 0; i < count; ++i) {
            std::string key, value;
            if (!String(&key) || !String(&value)) return false;
            keys.push_back(std::move(key));
            values.push_back(std::move(value));
        }
        *output = count ? arrow::key_value_metadata(std::move(keys), std::move(values)) : nullptr;
        return true;
    }
    bool empty() const { return text_.empty(); }

 private:
    std::string_view text_;
};

std::shared_ptr<arrow::DataType> CanonicalType(const std::string& name) {
    const std::unordered_map<std::string, std::shared_ptr<arrow::DataType>> types = {
        {"bool", arrow::boolean()},   {"int8", arrow::int8()},
        {"int16", arrow::int16()},    {"int32", arrow::int32()},
        {"int64", arrow::int64()},    {"uint8", arrow::uint8()},
        {"uint16", arrow::uint16()},  {"uint32", arrow::uint32()},
        {"uint64", arrow::uint64()},  {"float", arrow::float32()},
        {"double", arrow::float64()}, {"string", arrow::utf8()},
        {"binary", arrow::binary()},  {"fixed_size_binary[16]", arrow::fixed_size_binary(16)}};
    const auto found = types.find(name);
    return found == types.end() ? nullptr : found->second;
}

arrow::Result<std::shared_ptr<arrow::Schema>> ReadCanonical(std::string_view text) {
    CanonicalReader reader(text);
    size_t count = 0;
    if (!reader.Take("fields=") || !reader.Number(&count, ';') || count > text.size())
        return arrow::Status::Invalid("invalid managed Schema field count");
    std::vector<std::shared_ptr<arrow::Field>> fields;
    for (size_t i = 0; i < count; ++i) {
        std::string name, type;
        size_t nullable = 0;
        std::shared_ptr<arrow::KeyValueMetadata> metadata;
        if (!reader.String(&name) || !reader.Take(";") || !reader.String(&type) || !reader.Take(";") ||
            !reader.Number(&nullable, ';') || nullable > 1 || !reader.Metadata(&metadata) || !reader.Take(";"))
            return arrow::Status::Invalid("invalid managed Schema field");
        auto data_type = CanonicalType(type);
        if (!data_type) return arrow::Status::NotImplemented("unsupported managed Schema type: ", type);
        fields.push_back(arrow::field(name, data_type, nullable != 0, metadata));
    }
    std::shared_ptr<arrow::KeyValueMetadata> metadata;
    if (!reader.Take("schema_metadata=") || !reader.Metadata(&metadata) || !reader.empty())
        return arrow::Status::Invalid("invalid managed Schema metadata");
    return arrow::schema(std::move(fields), std::move(metadata));
}

std::string Cell(const ExplorationValue& value) {
    if (const auto* text = std::get_if<std::string>(&value)) return *text;
    if (const auto* bytes = std::get_if<std::vector<uint8_t>>(&value)) return {bytes->begin(), bytes->end()};
    if (const auto* n = std::get_if<int64_t>(&value)) return std::to_string(*n);
    return {};
}

class MetadataPlugin final : public IPlugin, public IManagedDatasetProvider, public IPublishedDatasetProvider {
 public:
    int Load(IQuerier*) override { return 0; }
    int Unload() override { return 0; }
    const char* Producer() const override { return "npm.basic"; }
    std::shared_ptr<IPublishedDatasetAdapter> Bind(const PublishedSource& source,
                                                   const std::string& contract) const override {
        return BindNpmPublication(source, contract);
    }
    bool Candidate(const ManagedRelation& r) const override {
        if (r.name == "npm_result_runs" || r.name == "npm_result_entities") return true;
        if (r.name.rfind("npm_", 0) != 0) return false;
        auto last = r.name.rfind('_');
        auto role = r.name.substr(last + 1);
        return role == "data" || role == "history" || role == "latest" || role == "final";
    }
    int Inspect(const ManagedRelation& r, const ManagedCatalogQuery& read, ManagedDatasetMetadata* output,
                DataSemanticsError* error) const override {
        auto changed = [&](const std::string& reason) {
            *error = {"SOURCE_CHANGED", reason, ""};
            return -1;
        };
        DatabaseBackend backend;
        if (!ParseBackend(r.dialect, &backend)) return 0;
        ExplorationResult catalog;
        if (backend == DatabaseBackend::kSqlite) {
            if (read("SELECT name FROM main.sqlite_schema WHERE type='table' AND name IN "
                     "('npm_result_entities','npm_result_runs')",
                     {}, &catalog))
                return -1;
        } else if (backend == DatabaseBackend::kClickHouse) {
            if (read("SELECT name FROM system.tables WHERE database=? AND name IN "
                     "('npm_result_entities','npm_result_runs')",
                     {r.database}, &catalog))
                return -1;
        } else {
            if (read("SELECT table_name FROM information_schema.tables WHERE table_schema=? AND table_name IN "
                     "('npm_result_entities','npm_result_runs') AND table_type='BASE TABLE'",
                     {r.schema}, &catalog))
                return -1;
        }
        if (catalog.rows.size() != 2) return 0;
        const auto prefix = QuoteIdentifier(backend, r.schema) + ".";
        const auto directory = prefix + QuoteIdentifier(backend, "npm_result_entities");
        const std::string dictionaries = "/resources/managed_dictionaries/";
        if (r.name == "npm_result_runs" || r.name == "npm_result_entities") {
            const std::vector<std::string> runs = {
                "run_id",        "task_id",    "input_namespace", "status",        "started_at_ns",   "completed_at_ns",
                "expires_at_ns", "error_code", "error_stage",     "error_message", "metadata_status", "purge_cursor"};
            const std::vector<std::string> entities = {
                "entity_id",       "schema_version",     "module_id",       "revision_semantics", "identity_column",
                "revision_column", "observed_at_column", "is_final_column", "schema_canonical",   "schema_fingerprint",
                "data_table",      "history_relation",   "latest_relation", "final_relation"};
            const auto& fields = r.name == "npm_result_runs" ? runs : entities;
            if (fields.size() != r.fields.size()) return changed("invalid NPM catalog structure");
            for (size_t i = 0; i < fields.size(); ++i)
                if (fields[i] != r.fields[i].name) return changed("invalid NPM catalog column");
            const std::string kind = r.name == "npm_result_runs" ? "runs" : "entities";
            *output = {Producer(), kind, "catalog", dictionaries + kind, "", nullptr};
            return 0;
        }
        ExplorationResult entries;
        auto sql =
            "SELECT "
            "entity_id,schema_version,schema_canonical,schema_fingerprint,data_table,history_relation,latest_relation,"
            "final_relation FROM " +
            directory + (backend == DatabaseBackend::kClickHouse ? " FINAL" : "") +
            " WHERE data_table=? OR history_relation=? OR latest_relation=? OR final_relation=? LIMIT 2";
        if (read(sql, {r.name, r.name, r.name, r.name}, &entries)) return -1;
        if (entries.rows.empty()) return 0;
        if (entries.rows.size() != 1) return changed("ambiguous NPM relation");
        const auto& row = entries.rows.front();
        const auto entity = Cell(row[0]), version = Cell(row[1]), canonical = Cell(row[2]);
        if (!IsEntityId(entity) || version.empty() || version.find_first_not_of("0123456789") != std::string::npos ||
            Fingerprint(canonical) != Cell(row[3]))
            return changed("invalid NPM entity or schema fingerprint");
        const char* roles[] = {"data", "history", "latest", "final"};
        std::string role;
        for (size_t i = 0; i < 4; ++i) {
            if (Cell(row[i + 4]) != r.name) continue;
            if (!role.empty()) return changed("ambiguous NPM relation role");
            role = roles[i];
        }
        if (role.empty()) return 0;
        auto parsed = ReadCanonical(canonical);
        if (!parsed.ok()) return changed(parsed.status().ToString());
        auto fields = (*parsed)->fields();
        if (r.fields.size() != fields.size() + (role == "data" ? 2 : 3))
            return changed("NPM relation field count changed");
        for (size_t i = 0; i < fields.size(); ++i) {
            const auto& f = fields[i];
            auto expected = DatabaseType(backend, *f->type(), f->nullable());
            if (NormalizeType(r.fields[i + 2].native_type) != NormalizeType(expected))
                return changed("NPM relation type changed: " + f->name());
        }
        fields.insert(fields.begin(), {arrow::field("__npm_run_id", arrow::utf8(), false),
                                       arrow::field("__npm_task_id", arrow::utf8(), false)});
        if (role != "data") fields.push_back(arrow::field("__npm_run_status", arrow::utf8(), false));
        *output = {Producer(), entity,
                   role,       dictionaries + entity + "_" + role,
                   canonical,  arrow::schema(std::move(fields), (*parsed)->metadata())};
        return 0;
    }
};
}  // namespace
}  // namespace flowsql::npm

BEGIN_PLUGIN_REGIST(flowsql::npm::MetadataPlugin)
____INTERFACE(flowsql::IID_PLUGIN, flowsql::IPlugin)
____INTERFACE(flowsql::IID_MANAGED_DATASET_PROVIDER, flowsql::IManagedDatasetProvider)
____INTERFACE(flowsql::IID_PUBLISHED_DATASET_PROVIDER, flowsql::IPublishedDatasetProvider)
END_PLUGIN_REGIST()
