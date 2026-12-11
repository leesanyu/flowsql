// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "artifact_plugin.h"
#include <rapidjson/schema.h>
#include <cassert>
#include <charconv>
#include <cmath>
#include <common/loader.hpp>
#include <fstream>
#include <regex>
#include "artifact_renderer.h"

namespace flowsql::artifacts {
using namespace dataset;
namespace {
Json Parse(const std::string& text, size_t maximum = 1048576) {
    Json value;
    if (text.size() <= maximum && JsonNestingWithin(text, 32)) value.Parse(text.data(), text.size());
    if (value.HasParseError() || !value.IsObject())
        throw AccessError("INVALID_REQUEST", "expected bounded JSON object");
    return value;
}
void Keys(const Value& value, std::initializer_list<const char*> allowed) {
    if (!value.IsObject()) throw AccessError("INVALID_REQUEST", "expected an object");
    const std::set<std::string> names(allowed.begin(), allowed.end());
    std::set<std::string> seen;
    for (const auto& m : value.GetObject())
        if (!names.count(Text(m.name)) || !seen.insert(Text(m.name)).second)
            throw AccessError("INVALID_REQUEST", "unknown or duplicate property");
}
std::string Required(const Value& value, const char* key) {
    auto text = Get(value, key);
    if (text.empty() || text.size() > 1024 || text.find('\0') != std::string::npos)
        throw AccessError("INVALID_REQUEST", std::string("invalid ") + key);
    return text;
}
uint64_t Number(const Value& value, const char* key, uint64_t fallback, uint64_t maximum) {
    if (!value.HasMember(key)) return fallback;
    if (!value[key].IsUint64() || value[key].GetUint64() > maximum)
        throw AccessError("INVALID_REQUEST", std::string("invalid ") + key);
    return value[key].GetUint64();
}
Json File(const std::string& path) {
    std::ifstream file(path);
    if (!file) throw AccessError("CONFIGURATION_ERROR", "cannot open artifact contract");
    return Parse(std::string(std::istreambuf_iterator<char>(file), {}));
}
bool WriteTool(const std::string& name) {
    return name == "save_evidence" || name == "save_report" || name == "save_selection" || name == "save_task_report";
}
void CollectDefinitions(const Value& value, const Value& available, Value& selected, Json::AllocatorType& allocator) {
    if (value.IsArray()) {
        for (const auto& item : value.GetArray()) CollectDefinitions(item, available, selected, allocator);
    } else if (value.IsObject()) {
        if (value.HasMember("$ref")) {
            const auto reference = Get(value, "$ref");
            const std::string prefix = "#/definitions/";
            assert(reference.rfind(prefix, 0) == 0);
            const auto name = reference.substr(prefix.size());
            assert(available.HasMember(name.c_str()));
            if (!selected.HasMember(name.c_str())) {
                selected.AddMember(Value(name.c_str(), allocator), Copy(available[name.c_str()], allocator), allocator);
                CollectDefinitions(available[name.c_str()], available, selected, allocator);
            }
        }
        for (const auto& member : value.GetObject()) CollectDefinitions(member.value, available, selected, allocator);
    }
}
void Integrity(bool condition) {
    if (!condition)
        throw AccessError("RESULT_INTEGRITY", "source result types, content or completeness failed validation", 502);
}
void DataBasis(const Value& basis, unsigned depth = 0) {
    Integrity(depth < 32 && basis.IsObject() && !Get(basis, "scope").empty());
    if (basis.HasMember("correlation")) {
        Integrity(!basis.HasMember("source") && basis.HasMember("complete") && basis["complete"].IsBool() &&
                  basis["complete"].GetBool());
        const auto& correlation = basis["correlation"];
        Integrity(correlation.IsObject() && correlation.HasMember("complete") && correlation["complete"].IsBool() &&
                  correlation["complete"].GetBool() && correlation.HasMember("inputs") &&
                  correlation["inputs"].IsArray() && correlation["inputs"].Size() == 2 &&
                  basis.HasMember("field_lineage") && basis["field_lineage"].IsArray());
        for (const auto& input : correlation["inputs"].GetArray()) {
            Integrity(input.IsObject() && !Get(input, "result_ref").empty() && input.HasMember("basis"));
            const auto& child = input["basis"];
            Integrity(child.IsObject() && child.HasMember("complete") && child["complete"].IsBool() &&
                      child["complete"].GetBool());
            DataBasis(child, depth + 1);
        }
    } else {
        Integrity(basis.HasMember("source") && basis["source"].IsObject());
        const auto& source = basis["source"];
        Integrity(source.HasMember("description") && source["description"].IsObject() &&
                  source.HasMember("source_ref") && source["source_ref"].IsObject() &&
                  !Get(source["source_ref"], "source_id").empty() &&
                  !Get(source["source_ref"], "source_revision").empty());
    }
}
void Cell(const Value& cell) {
    if (cell.IsNull()) return;
    Integrity(cell.IsObject() && cell.MemberCount() == 2 && cell.HasMember("type") && cell.HasMember("value") &&
              cell["type"].IsString() && cell["value"].IsString());
    const auto type = Get(cell, "type"), value = Get(cell, "value");
    if (type == "int64") {
        int64_t number;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
        Integrity(parsed.ec == std::errc() && parsed.ptr == value.data() + value.size());
    } else if (type == "float64") {
        double number;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
        Integrity(parsed.ec == std::errc() && parsed.ptr == value.data() + value.size() && std::isfinite(number));
    } else if (type == "decimal") {
        Integrity(std::regex_match(value, std::regex("-?[0-9]+(\\.[0-9]+)?")));
    } else if (type == "binary_hex") {
        Integrity(value.size() % 2 == 0 && value.find_first_not_of("0123456789abcdef") == std::string::npos);
    } else
        Integrity(type == "string");
}
}  // namespace
ArtifactPlugin::~ArtifactPlugin() { Stop(); }
int ArtifactPlugin::Option(const char* text) {
    try {
        const std::string argument = text ? text : "";
        const std::string prefix = "config_file=";
        if (argument.rfind(prefix, 0) != 0 || argument.size() <= prefix.size() || argument[prefix.size()] != '/')
            throw AccessError("CONFIGURATION_ERROR", "artifact plugin requires config_file=<absolute JSON path>");
        const auto options = File(argument.substr(prefix.size()));
        Keys(options, {"state_path", "contract_file", "subjects", "web_root", "chromium_executable", "task_upstream"});
        task_upstream_ = Get(options, "task_upstream");
        if (!task_upstream_.empty() &&
            !std::regex_match(task_upstream_, std::regex("https?://[A-Za-z0-9.\\-]+:[0-9]+")))
            throw AccessError("CONFIGURATION_ERROR", "task_upstream requires a configured HTTP origin");
        chromium_executable_ =
            options.HasMember("chromium_executable") ? Required(options, "chromium_executable") : "chromium";
        if (options.HasMember("chromium_executable") && chromium_executable_[0] != '/')
            throw AccessError("CONFIGURATION_ERROR", "chromium_executable must be an absolute installed executable");
        web_root_ = Get(options, "web_root", std::string(get_absolute_process_path()) + "/artifacts");
        if (web_root_.empty() || web_root_[0] != '/')
            throw AccessError("CONFIGURATION_ERROR", "web_root must be an absolute installed assets path");
        state_path_ = Required(options, "state_path");
        if (state_path_[0] != '/')
            throw AccessError("CONFIGURATION_ERROR", "artifact state requires an absolute persistent path");
        contract_ = File(Required(options, "contract_file"));
        if (!contract_.HasMember("tools") || !contract_["tools"].IsArray() || !contract_.HasMember("definitions") ||
            !contract_["definitions"].IsObject())
            throw AccessError("CONFIGURATION_ERROR", "artifact tool schemas and definitions are required");
        if (!options.HasMember("subjects") || !options["subjects"].IsArray() || options["subjects"].Empty())
            throw AccessError("CONFIGURATION_ERROR", "explicit artifact subject permissions are required");
        grants_.clear();
        for (const auto& item : options["subjects"].GetArray()) {
            Keys(item, {"principal", "permissions", "max_bytes", "max_objects"});
            Grant grant;
            if (!item.HasMember("permissions") || !item["permissions"].IsArray())
                throw AccessError("CONFIGURATION_ERROR", "permissions must be an explicit array");
            for (const auto& permission : item["permissions"].GetArray()) {
                if (!permission.IsString() || (Text(permission) != "read" && Text(permission) != "write"))
                    throw AccessError("CONFIGURATION_ERROR", "unknown artifact permission");
                grant.permissions.insert(Text(permission));
            }
            grant.quota.bytes = Number(item, "max_bytes", 268435456, 268435456);
            grant.quota.objects = Number(item, "max_objects", 10000, 10000);
            if (!grants_.emplace(Required(item, "principal"), std::move(grant)).second)
                throw AccessError("CONFIGURATION_ERROR", "duplicate artifact principal");
        }
        for (auto& tool : contract_["tools"].GetArray()) {
            // Local references belong to the tool schema root published to MCP.
            for (const auto* name : {"inputSchema", "outputSchema"}) {
                Value definitions(rapidjson::kObjectType);
                CollectDefinitions(tool[name], contract_["definitions"], definitions, contract_.GetAllocator());
                if (!definitions.ObjectEmpty())
                    tool[name].AddMember("definitions", definitions, contract_.GetAllocator());
                rapidjson::SchemaDocument validated(tool[name]);
            }
        }
        return 0;
    } catch (const AccessError& e) {
        std::fprintf(stderr, "Artifacts configuration: %s\n", e.what());
        return -1;
    }
}
int ArtifactPlugin::Load(IQuerier* querier) {
    querier_ = querier;
    return 0;
}
int ArtifactPlugin::Start() {
    gateway_ = static_cast<IAccessGateway*>(querier_->First(IID_ACCESS_GATEWAY));
    if (!gateway_) {
        std::fprintf(stderr, "Artifacts requires the data-access gateway\n");
        return -1;
    }
    try {
        store_ = std::make_unique<ArtifactStore>(state_path_);
        StartExports();
        return 0;
    } catch (const AccessError& e) {
        std::fprintf(stderr, "Artifacts startup: %s\n", e.what());
        return -1;
    }
}
int ArtifactPlugin::Stop() {
    StopExports();
    store_.reset();
    gateway_ = nullptr;
    return 0;
}
int ArtifactPlugin::Unload() { return Stop(); }
Json ArtifactPlugin::Tools(const std::string& principal) const {
    Json output(rapidjson::kArrayType);
    auto found = grants_.find(principal);
    if (found == grants_.end()) return output;
    for (const auto& tool : contract_["tools"].GetArray())
        if (found->second.permissions.count(WriteTool(Get(tool, "name")) ? "write" : "read"))
            output.PushBack(Copy(tool, output.GetAllocator()), output.GetAllocator());
    return output;
}
bool ArtifactPlugin::Asset(const std::string& path, std::string* mime, std::string* body) const {
    const std::map<std::string, std::string> assets{{"/artifacts/", "text/html; charset=utf-8"},
                                                    {"/artifacts/apps.html", "text/html; charset=utf-8"},
                                                    {"/artifacts/app.js", "application/javascript"},
                                                    {"/artifacts/component.js", "application/javascript"},
                                                    {"/artifacts/style.css", "text/css"}};
    auto found = assets.find(path);
    if (found == assets.end()) return false;
    const auto filename = path == "/artifacts/" ? "index.html" : path.substr(11);
    std::ifstream file(web_root_ + "/" + filename, std::ios::binary);
    if (!file) throw AccessError("RENDER_UNAVAILABLE", "installed reader assets are unavailable", 503);
    *body = std::string(std::istreambuf_iterator<char>(file), {});
    if (body->size() > 4194304) throw AccessError("RENDER_LIMIT", "reader asset exceeds budget", 500);
    *mime = found->second;
    return true;
}
Json ArtifactPlugin::Capture(const std::string& principal, const std::string& result) {
    Json request(rapidjson::kObjectType);
    Set(request, "result_ref", result, request.GetAllocator());
    request.AddMember("duration_ms", 300000, request.GetAllocator());
    auto lease = gateway_->Invoke(principal, "acquire_result_lease", request);
    Json release(rapidjson::kObjectType);
    Set(release, "lease_id", Required(lease, "lease_id"), release.GetAllocator());
    Json snapshot;
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        std::string material, header, digest, schema_digest;
        uint64_t total = 0, bytes = 0, offset = 0, limit = 1000;
        bool first = true;
        Value rows(rapidjson::kArrayType);
        do {
            if (std::chrono::steady_clock::now() >= deadline)
                throw AccessError("ARTIFACT_TIMEOUT", "evidence copy exceeded 60 seconds", 408);
            auto read = Parse("{}");
            Set(read, "result_ref", result, read.GetAllocator());
            Set(read, "lease_id", Get(release, "lease_id"), read.GetAllocator());
            read.AddMember("offset", offset, read.GetAllocator()).AddMember("limit", limit, read.GetAllocator());
            Json page;
            try {
                page = gateway_->Invoke(principal, "read_result", read);
            } catch (const AccessError& e) {
                if (e.code != "RESULT_PAGE_LIMIT" || limit == 1) throw;
                limit = std::max<uint64_t>(1, limit / 2);
                continue;
            }
            Integrity(Get(page, "result_ref") == result && page.HasMember("fields") && page["fields"].IsArray() &&
                      page.HasMember("rows") && page["rows"].IsArray() && page.HasMember("row_json") &&
                      page["row_json"].IsArray() && page.HasMember("total_rows") && page["total_rows"].IsUint64() &&
                      page.HasMember("byte_count") && page["byte_count"].IsUint64() && page.HasMember("offset") &&
                      page["offset"].IsUint64() && page["offset"].GetUint64() == offset && page.HasMember("has_more") &&
                      page["has_more"].IsBool());
            if (first) {
                total = page["total_rows"].GetUint64();
                bytes = page["byte_count"].GetUint64();
                Integrity(total <= 65536 && bytes <= 67108864);
                // Headers contain frozen descriptions and may exceed identifier length.
                header = Get(page, "integrity_header");
                snapshot = Parse(header);
                Integrity(snapshot.HasMember("fields") && snapshot["fields"].IsArray() && snapshot.HasMember("basis") &&
                          snapshot["basis"].IsObject() && !snapshot.HasMember("rows"));
                digest = Required(page, "content_sha256");
                schema_digest = Required(page, "schema_sha256");
                Integrity(Hash(Canonical(snapshot["fields"])) == schema_digest);
                std::set<std::string> fields;
                for (const auto& field : snapshot["fields"].GetArray())
                    Integrity(field.IsObject() && !Get(field, "field_id").empty() &&
                              fields.insert(Get(field, "field_id")).second && field.HasMember("native_type") &&
                              field["native_type"].IsString() && !Get(field, "logical_type").empty() &&
                              field.HasMember("nullable") && field["nullable"].IsBool());
                material = header + "\n";
                first = false;
            }
            Integrity(Get(page, "integrity_header") == header && Get(page, "content_sha256") == digest &&
                      Get(page, "schema_sha256") == schema_digest && page["total_rows"].GetUint64() == total &&
                      page["byte_count"].GetUint64() == bytes &&
                      Canonical(page["fields"]) == Canonical(snapshot["fields"]) &&
                      page["rows"].Size() == page["row_json"].Size() && page["rows"].Size() <= limit &&
                      offset + page["rows"].Size() <= total);
            for (size_t i = 0; i < page["rows"].Size(); ++i) {
                const auto& row = page["rows"][i];
                Integrity(row.IsArray() && row.Size() == snapshot["fields"].Size() && page["row_json"][i].IsString());
                for (const auto& cell : row.GetArray()) Cell(cell);
                const auto raw = Text(page["row_json"][i]);
                Integrity(Canonical(row) == raw);
                material += raw + "\n";
                Integrity(material.size() <= 67108864 + 65536 + 1);
                rows.PushBack(Copy(row, snapshot.GetAllocator()), snapshot.GetAllocator());
            }
            offset += page["rows"].Size();
            Integrity(page["has_more"].GetBool() == (offset < total) && (offset == total || !page["rows"].Empty()));
        } while (first || offset < total);
        Integrity(Hash(material) == digest);
        auto& a = snapshot.GetAllocator();
        snapshot.AddMember("rows", rows, a);
        Integrity(Canonical(snapshot).size() == bytes);
        const bool manifest = Get(snapshot["basis"], "scope") == "analysis_manifest";
        Integrity(!manifest || (total == 0 && snapshot["fields"].Empty()));
        Integrity(!Get(snapshot["basis"], "scope").empty());
        if (!manifest) DataBasis(snapshot["basis"]);
        if (snapshot["basis"].HasMember("field_lineage")) {
            const auto& lineage = snapshot["basis"]["field_lineage"];
            Integrity(lineage.IsArray() && lineage.Size() == snapshot["fields"].Size());
            std::set<std::string> fields;
            for (const auto& field : snapshot["fields"].GetArray()) fields.insert(Get(field, "field_id"));
            for (const auto& origin : lineage.GetArray())
                Integrity(origin.IsObject() && fields.erase(Get(origin, "field_id")) == 1);
        }
        Set(snapshot, "evidence_kind", manifest ? "analysis_manifest" : "data", a);
        Set(snapshot, "result_ref", result, a);
        Set(snapshot, "content_sha256", digest, a);
        Set(snapshot, "schema_sha256", schema_digest, a);
        Set(snapshot, "integrity_header", header, a);
        snapshot.AddMember("total_rows", total, a).AddMember("byte_count", bytes, a);
        if (std::chrono::steady_clock::now() >= deadline)
            throw AccessError("ARTIFACT_TIMEOUT", "evidence copy exceeded 60 seconds", 408);
    } catch (...) {
        gateway_->Invoke(principal, "release_result_lease", release);
        throw;
    }
    gateway_->Invoke(principal, "release_result_lease", release);
    return snapshot;
}
Json ArtifactPlugin::Invoke(const std::string& principal, const std::string& tool, const Value& args) {
    auto grant = grants_.find(principal);
    if (grant == grants_.end() || !grant->second.permissions.count(WriteTool(tool) ? "write" : "read"))
        throw AccessError("FORBIDDEN", "artifact permission is required", 403);
    if (tool == "export_report") {
        auto operation = store_->BeginExport(principal, args, grant->second.quota);
        export_ready_.notify_one();
        return operation;
    }
    if (tool == "cancel_artifact_export") {
        std::lock_guard<std::mutex> lock(export_mutex_);
        const auto id = Get(args, "operation_id");
        auto operation = store_->CancelExport(principal, id);
        if (Get(operation, "status") == "cancelling" && exporting_ == id) export_cancel_ = true;
        export_ready_.notify_one();
        return operation;
    }
    if (tool == "read_artifact_export")
        return store_->ReadExport(principal, Get(args, "operation_id"), Number(args, "offset", 0, 33554432),
                                  Number(args, "limit", 65536, 65536));
    if (WriteTool(tool)) {
        std::lock_guard<std::mutex> lock(save_mutex_);
        auto retry = store_->Retry(principal, Get(args, "request_id"), Hash(Canonical(args)));
        if (!retry.IsNull()) return retry;
        if (tool == "save_task_report") return SaveTaskReport(principal, args, grant->second.quota);
        if (tool == "save_selection") return store_->SaveSelection(principal, args, grant->second.quota);
        if (tool == "save_report") return store_->SaveReport(principal, args, grant->second.quota);
        auto snapshot = Capture(principal, Get(args, "result_ref"));
        return store_->SaveEvidence(principal, args, snapshot, grant->second.quota);
    }
    if (tool == "get_artifact_image") {
        const auto report = store_->Report(principal, Get(args, "report_id"), args["revision"].GetUint64());
        const Value* block = nullptr;
        for (const auto& b : report["blocks"].GetArray())
            if (Get(b, "block_id") == Get(args, "block_id")) block = &b;
        if (!block || Get(*block, "kind") == "text" || Get(*block, "kind") == "table")
            throw AccessError("INVALID_CHART", "select a saved chart block", 422);
        const auto evidence = store_->Evidence(principal, Get(*block, "evidence_id"));
        std::unique_lock<std::mutex> rendering(render_mutex_, std::try_to_lock);
        if (!rendering.owns_lock()) throw AccessError("BUSY", "static renderer is busy", 429);
        Json input(rapidjson::kObjectType);
        input.AddMember("block", Copy(*block, input.GetAllocator()), input.GetAllocator())
            .AddMember("evidence", Copy(evidence, input.GetAllocator()), input.GetAllocator());
        auto output = RunArtifactRenderer(web_root_ + "/render.mjs", input, {10000, 2097152, 192, nullptr});
        if (!output.HasMember("svg") || !output["svg"].IsString())
            throw AccessError("RENDER_FAILED", "static renderer did not return SVG", 500);
        auto& a = output.GetAllocator();
        Set(output, "mime_type", "image/svg+xml", a);
        Set(output, "report_id", Get(args, "report_id"), a);
        output.AddMember("report_revision", args["revision"].GetUint64(), a);
        Set(output, "block_id", Get(args, "block_id"), a);
        Set(output, "content_sha256", Hash(Get(output, "svg")), a);
        Set(output, "evidence_sha256", Get(evidence, "content_sha256"), a);
        if (Encode(output).size() > 1048576) throw AccessError("RENDER_LIMIT", "SVG response exceeds 1 MiB", 413);
        return output;
    }
    if (tool == "get_selection") return store_->Selection(principal, Get(args, "selection_id"));
    if (tool == "get_report")
        return store_->Report(principal, Get(args, "report_id"), Number(args, "revision", 0, 65536));
    if (tool == "get_artifact_operation") return store_->Operation(principal, Get(args, "request_id"));
    if (tool == "list_artifacts")
        return store_->List(principal, Get(args, "kind"), Number(args, "offset", 0, 65536),
                            Number(args, "limit", 32, 100));
    if (tool == "get_evidence") {
        auto output = store_->Evidence(principal, Get(args, "evidence_id"));
        auto& a = output.GetAllocator();
        const auto offset = Number(args, "offset", 0, 65536), limit = Number(args, "limit", 100, 1000);
        const uint64_t total = output["rows"].Size();
        Value page(rapidjson::kArrayType);
        for (uint64_t i = std::min(offset, total); i < total && i - offset < limit; ++i)
            page.PushBack(Copy(output["rows"][i], a), a);
        output["rows"] = std::move(page);
        output.AddMember("offset", offset, a).AddMember("has_more", offset < total && limit < total - offset, a);
        if (Encode(output).size() > 1048576)
            throw AccessError("RESULT_PAGE_LIMIT", "evidence page exceeds 1 MiB; request fewer rows", 413);
        return output;
    }
    throw AccessError("UNSUPPORTED_OPERATION", "unknown artifact tool", 422);
}
}  // namespace flowsql::artifacts
BEGIN_PLUGIN_REGIST(flowsql::artifacts::ArtifactPlugin)
____INTERFACE(flowsql::IID_PLUGIN, flowsql::IPlugin)
____INTERFACE(flowsql::IID_ACCESS_TOOL_MODULE, flowsql::IAccessToolModule)
____INTERFACE(flowsql::IID_ACCESS_WEB_MODULE, flowsql::IAccessWebModule)
END_PLUGIN_REGIST()
