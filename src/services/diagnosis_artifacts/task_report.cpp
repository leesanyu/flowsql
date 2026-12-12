// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <framework/interfaces/irouter_handle.h>
#include <httplib.h>
#include <chrono>
#include <common/loader.hpp>
#include <common/task_result_contract.hpp>
#include "artifact_plugin.h"
#include "display_validation.h"

namespace flowsql::artifacts {
using namespace dataset;
Json ArtifactPlugin::TaskCall(const std::string& operation, const Value& arguments) {
    const auto path = "/tasks/results/" + operation;
    std::string body;
    int status = 0;
    if (!task_upstream_.empty()) {
        httplib::Client client(task_upstream_);
        client.set_connection_timeout(5);
        client.set_read_timeout(10);
        const auto response = client.Post(path, Encode(arguments), "application/json");
        if (!response) throw AccessError("UNAVAILABLE", "task execution node unavailable", 503);
        status = response->status == 200 ? 0 : response->status;
        body = response->body;
    } else {
        fnRouterHandler handler;
        querier_->Traverse(IID_ROUTER_HANDLE, [&](void* candidate) {
            static_cast<IRouterHandle*>(candidate)->EnumRoutes([&](const RouteItem& route) {
                if (route.method == "POST" && route.uri == path) handler = route.handler;
            });
            return 0;
        });
        if (!handler) throw AccessError("UNAVAILABLE", "task reader or configured task_upstream required", 503);
        status = handler(path, Encode(arguments), body);
    }
    if (status) {
        Json issue;
        if (body.size() <= 1048576 && JsonNestingWithin(body, 32)) issue.Parse(body.c_str());
        if (issue.IsObject() && issue.HasMember("error") && issue["error"].IsObject() &&
            !Get(issue["error"], "code").empty())
            throw AccessError(Get(issue["error"], "code"), Get(issue["error"], "message"), status > 0 ? status : 503);
        throw AccessError("TASK_RESULT_UNAVAILABLE", "task result read rejected", status > 0 ? status : 503);
    }
    auto output = task_results::Parse(body);
    if (output.HasMember("error")) throw AccessError("RESULT_INTEGRITY", "task reader returned an error", 503);
    return output;
}
Json ArtifactPlugin::SaveTaskReport(const std::string& owner, const Value& args, const Quota& quota) {
    task_results::Keys(args, {"task_id", "result_id", "request_id", "title"});
    Json request(rapidjson::kObjectType);
    auto& a = request.GetAllocator();
    for (const auto* key : {"task_id", "result_id"}) Set(request, key, Get(args, key), a);
    auto manifest = TaskCall("describe", request);
    if (Get(manifest, "state") != "ready") throw AccessError("RESULT_EXPIRED", "task result has expired", 410);
    Set(request, "action", "acquire", a);
    request.AddMember("ttl_ms", 300000, a);
    auto acquired = TaskCall("lease", request);
    request.RemoveMember("ttl_ms");
    Set(request, "action", "release", a);
    Set(request, "lease_id", Get(acquired, "lease_id"), a);
    const auto release = [&] { TaskCall("lease", request); };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    try {
        Json report(rapidjson::kObjectType);
        auto& r = report.GetAllocator();
        Set(report, "title", Get(args, "title"), r);
        auto context = task_results::Parse("{}");
        Set(context, "revision", Get(manifest, "content_sha256"), context.GetAllocator());
        Set(context, "purpose", "SQL task analysis", context.GetAllocator());
        Set(context, "observation", "historical", context.GetAllocator());
        Set(context, "scope_note", Get(manifest["basis"], "scope"), context.GetAllocator());
        Set(report, "context", Copy(context, r), r);
        Value evidence_ids(rapidjson::kArrayType), blocks(rapidjson::kArrayType);
        std::map<std::string, std::string> saved;
        uint64_t bytes = 0;
        const auto internal_request = [&](const std::string& suffix) {
            Json value(rapidjson::kObjectType);
            Set(value, "request_id", "task-copy:" + Hash(Get(args, "request_id") + ":" + suffix), value.GetAllocator());
            return value;
        };
        for (const auto& dataset : manifest["datasets"].GetArray()) {
            const auto identity = Get(dataset, "dataset_id");
            Json snapshot(rapidjson::kObjectType);
            auto& s = snapshot.GetAllocator();
            Set(snapshot, "evidence_kind", "data", s);
            Set(snapshot, "result_ref", "task:" + Get(args, "result_id") + ":" + identity, s);
            Set(snapshot, "fields", Copy(dataset["fields"], s), s);
            for (auto& field : snapshot["fields"].GetArray()) {
                Set(field, "native_type", Get(field, "arrow_type"), s);
                field.RemoveMember("arrow_type");
                field.RemoveMember("unit");
                field.RemoveMember("null_meaning");
            }
            auto basis = task_results::Parse("{}");
            auto& b = basis.GetAllocator();
            Set(basis, "scope", Get(manifest["basis"], "scope"), b);
            Set(basis, "operator_execution", Copy(manifest, b), b);
            Set(basis, "dataset_id", identity, b);
            Set(snapshot, "basis", Copy(basis, s), s);
            Value rows(rapidjson::kArrayType);
            uint64_t offset = 0;
            uint64_t page_limit = 1000;
            auto read = task_results::Parse(Encode(request));
            read.RemoveMember("action");
            Set(read, "dataset_id", identity, read.GetAllocator());
            do {
                if (std::chrono::steady_clock::now() >= deadline)
                    throw AccessError("ARTIFACT_TIMEOUT", "task report copy exceeded 60 seconds", 408);
                Set(read, "offset", Value(offset), read.GetAllocator());
                Set(read, "limit", Value(page_limit), read.GetAllocator());
                Json page;
                try {
                    page = TaskCall("read", read);
                } catch (const AccessError& issue) {
                    if (issue.code != "RESULT_PAGE_LIMIT" || page_limit == 1) throw;
                    page_limit = std::max<uint64_t>(1, page_limit / 2);
                    continue;
                }
                if (Get(page, "content_sha256") != Get(dataset, "content_sha256") ||
                    Canonical(page["fields"]) != Canonical(dataset["fields"]) || page["offset"].GetUint64() != offset ||
                    page["total_rows"].GetUint64() != dataset["row_count"].GetUint64())
                    throw AccessError("RESULT_INTEGRITY", "task dataset identity changed during copy", 503);
                bytes += Encode(page["rows"]).size();
                if (bytes > 67108864 || offset + page["rows"].Size() > 65536)
                    throw AccessError("ARTIFACT_LIMIT", "task report copy exceeds 64 MiB or 65,536 rows per table",
                                      413);
                for (const auto& row : page["rows"].GetArray()) rows.PushBack(Copy(row, s), s);
                offset += page["rows"].Size();
                if (!page["has_more"].GetBool()) break;
                if (page["rows"].Empty()) throw AccessError("RESULT_INTEGRITY", "empty nonterminal task page", 503);
            } while (true);
            if (offset != dataset["row_count"].GetUint64())
                throw AccessError("RESULT_INTEGRITY", "incomplete task dataset", 503);
            Set(snapshot, "rows", std::move(rows), s);
            auto header = task_results::Parse("{}");
            Set(header, "fields", Copy(snapshot["fields"], header.GetAllocator()), header.GetAllocator());
            Set(header, "basis", Copy(snapshot["basis"], header.GetAllocator()), header.GetAllocator());
            const auto encoded_header = Canonical(header);
            auto material = encoded_header + "\n";
            for (const auto& row : snapshot["rows"].GetArray()) material += Canonical(row) + "\n";
            const auto byte_count = Canonical(snapshot).size();
            Set(snapshot, "content_sha256", Hash(material), s);
            Set(snapshot, "schema_sha256", Hash(Canonical(snapshot["fields"])), s);
            Set(snapshot, "integrity_header", encoded_header, s);
            snapshot.AddMember("total_rows", offset, s).AddMember("byte_count", uint64_t(byte_count), s);
            auto save = internal_request(identity);
            Set(save, "result_ref", Get(snapshot, "result_ref"), save.GetAllocator());
            auto receipt = store_->SaveEvidence(owner, save, snapshot, quota);
            saved[identity] = Get(receipt, "evidence_id");
            evidence_ids.PushBack(Value(saved.at(identity).c_str(), r), r);
        }
        for (const auto& view : manifest["views"].GetArray()) {
            Value block(rapidjson::kObjectType);
            Set(block, "block_id", Get(view, "view_id"), r);
            Set(block, "kind", Get(view, "kind"), r);
            Set(block, "title", Get(view, "title", Get(view, "view_id")), r);
            if (Get(view, "kind") == "text") {
                Set(block, "text", Get(view, "description", Get(view, "title")), r);
                Value ids(rapidjson::kArrayType);
                ids.PushBack(Value(saved.at(Get(view, "dataset_id")).c_str(), r), r);
                block.AddMember("evidence_ids", ids, r);
            } else {
                Set(block, "evidence_id", saved.at(Get(view, "dataset_id")), r);
                Set(block, "mapping", Copy(view["mapping"], r), r);
                if (Get(view, "kind") == "box" && block["mapping"].HasMember("x")) {
                    Set(block["mapping"], "group", Get(block["mapping"], "x"), r);
                    block["mapping"].RemoveMember("x");
                }
                if (view.HasMember("options")) Set(block, "options", Copy(view["options"], r), r);
                for (const auto* key : {"filters", "controls", "drilldown"})
                    if (view.HasMember(key)) Set(block, key, Copy(view[key], r), r);
                if (view.HasMember("selection")) {
                    auto selection = Copy(view["selection"], r);
                    Set(selection, "evidence_id", saved.at(Get(selection, "dataset_id")), r);
                    selection.RemoveMember("dataset_id");
                    if (selection.HasMember("lookup")) {
                        auto& join = selection["lookup"];
                        Set(join, "evidence_id", saved.at(Get(join, "dataset_id")), r);
                        join.RemoveMember("dataset_id");
                    }
                    Set(block, "selection", std::move(selection), r);
                }
                Value formats(rapidjson::kObjectType);
                for (const auto& dataset : manifest["datasets"].GetArray())
                    if (Get(dataset, "dataset_id") == Get(view, "dataset_id"))
                        for (const auto& field : dataset["fields"].GetArray())
                            if (!Get(field, "unit").empty()) {
                                Value format(rapidjson::kObjectType);
                                Set(format, "style", "plain", r);
                                Set(format, "unit", Get(field, "unit"), r);
                                Set(formats, Get(field, "field_id").c_str(), std::move(format), r);
                            }
                if (!formats.ObjectEmpty()) Set(block, "formats", std::move(formats), r);
            }
            blocks.PushBack(block, r);
        }
        if (blocks.Empty()) {
            Value block(rapidjson::kObjectType);
            Set(block, "block_id", "data", r);
            Set(block, "kind", "table", r);
            Set(block, "evidence_id", saved.at("primary"), r);
            block.AddMember("mapping", Value(rapidjson::kObjectType), r);
            blocks.PushBack(block, r);
        }
        report.AddMember("evidence_ids", evidence_ids, r)
            .AddMember("blocks", blocks, r)
            .AddMember("findings", Value(rapidjson::kArrayType), r);
        Value author(rapidjson::kObjectType);
        Set(author, "kind", "human", r);
        Set(author, "label", owner, r);
        report.AddMember("author", author, r);
        auto receipt = store_->SaveCapturedReport(owner, args, report, quota);
        release();
        return receipt;
    } catch (...) {
        release();
        throw;
    }
}
}  // namespace flowsql::artifacts
