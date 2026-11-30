// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <services/diagnosis_artifacts/artifact_store.h>
#include <unistd.h>
#include <cassert>

using namespace flowsql::dataset;
using namespace flowsql::artifacts;
using flowsql::AccessError;
Json Parse(const char* text) {
    Json value;
    value.Parse(text);
    assert(!value.HasParseError());
    return value;
}
template <class F>
void Error(const char* code, F action) {
    bool rejected = false;
    try {
        action();
    } catch (const AccessError& e) {
        rejected = e.code == code;
    }
    assert(rejected);
}
int main() {
    char directory[] = "/tmp/flowsql-artifact-exports-XXXXXX";
    assert(mkdtemp(directory));
    const std::string path = std::string(directory) + "/artifacts.db";
    Quota quota;
    auto report = Parse(R"({"request_id":"report","expected_revision":0,"report":{"title":"历史中文",
        "context":{"revision":"ctx","purpose":"offline","observation":"saved"},"evidence_ids":[],
        "blocks":[{"block_id":"text","kind":"text","text":"immutable","evidence_ids":[]}],"findings":[],"author":{"kind":"human"}}})");
    auto args = Parse(R"({"request_id":"export1","report_id":"","revision":1,"format":"markdown"})");
    std::string id, running, queued;
    {
        ArtifactStore store(path);
        const auto saved = store.SaveReport("alice", report, quota);
        Set(args, "report_id", Get(saved, "report_id"), args.GetAllocator());
        Error("NOT_FOUND", [&] { store.BeginExport("bob", args, quota); });
        Error("ARTIFACT_QUOTA", [&] { store.BeginExport("alice", args, Quota{1, 100}); });
        assert(store.Retry("alice", "export1", "").IsNull());
        auto first = store.BeginExport("alice", args, quota);
        id = Get(first, "operation_id");
        assert(Canonical(first) == Canonical(store.BeginExport("alice", args, quota)));
        assert(Get(first, "status") == "queued");
        auto changed = Parse(Canonical(args).c_str());
        Set(changed, "format", "pdf", changed.GetAllocator());
        Error("REQUEST_CONFLICT", [&] { store.BeginExport("alice", changed, quota); });
        Error("NOT_FOUND", [&] { store.CancelExport("bob", id); });
        Error("NOT_FOUND", [&] { store.ReadExport("bob", id, 0, 10); });
        Error("EXPORT_NOT_READY", [&] { store.ReadExport("alice", id, 0, 10); });
        const auto claimed = store.ClaimExport();
        assert(Get(claimed, "status") == "running");
        assert(Get(store.Operation("alice", "export1"), "status") == "running");
        auto edit = Parse(Canonical(report).c_str());
        Set(edit, "request_id", "edit", edit.GetAllocator());
        Set(edit, "report_id", Get(saved, "report_id"), edit.GetAllocator());
        edit["expected_revision"].SetUint64(1);
        Set(edit["report"], "title", "新修订", edit.GetAllocator());
        store.SaveReport("alice", edit, quota);
        Error("REVISION_CONFLICT", [&] {
            Set(edit, "request_id", "conflict", edit.GetAllocator());
            store.SaveReport("alice", edit, quota);
        });
        assert(Get(store.ExportContent("alice", claimed)["report"], "title") == "历史中文");
        const std::string bytes("PK\0fixture", 10);
        store.CompleteExport("alice", id, bytes, quota);
        const auto done = store.Operation("alice", "export1");
        assert(Get(done, "status") == "completed" && done["byte_size"].GetUint64() == 10);
        assert(Get(done, "content_sha256") == Hash(bytes));
        auto chunk = store.ReadExport("alice", id, 0, 3);
        assert(Get(chunk, "data_base64") == "UEsA" && chunk["next_offset"].GetUint64() == 3);
        assert(chunk["has_more"].GetBool());
        assert(!store.ReadExport("alice", id, 10, 3)["has_more"].GetBool());
        Error("INVALID_REQUEST", [&] { store.ReadExport("alice", id, 11, 1); });
        assert(Get(store.CancelExport("alice", id), "status") == "completed");
        Set(args, "request_id", "cancel", args.GetAllocator());
        const auto cancel = store.BeginExport("alice", args, quota);
        assert(Get(store.CancelExport("alice", Get(cancel, "operation_id")), "status") == "cancelled");
        assert(store.ClaimExport().IsNull());
        Set(args, "request_id", "running-cancel", args.GetAllocator());
        running = Get(store.BeginExport("alice", args, quota), "operation_id");
        store.ClaimExport();
        assert(Get(store.CancelExport("alice", running), "status") == "cancelling");
        store.CompleteExport("alice", running, bytes, quota);
        assert(Get(store.Operation("alice", "running-cancel"), "status") == "cancelled");
        Error("EXPORT_NOT_READY", [&] { store.ReadExport("alice", running, 0, 1); });
        Set(args, "request_id", "failure", args.GetAllocator());
        const auto failed = store.BeginExport("alice", args, quota);
        store.ClaimExport();
        Error("ARTIFACT_QUOTA",
              [&] { store.CompleteExport("alice", Get(failed, "operation_id"), bytes, Quota{1, 100}); });
        store.FailExport("alice", Get(failed, "operation_id"), "ARTIFACT_QUOTA");
        assert(Get(store.Operation("alice", "failure"), "error_code") == "ARTIFACT_QUOTA");
        Set(args, "request_id", "interrupted-running", args.GetAllocator());
        running = Get(store.BeginExport("alice", args, quota), "operation_id");
        store.ClaimExport();
        Set(args, "request_id", "interrupted-queued", args.GetAllocator());
        queued = Get(store.BeginExport("alice", args, quota), "operation_id");
        Set(args, "request_id", "busy", args.GetAllocator());
        Error("BUSY", [&] { store.BeginExport("alice", args, quota); });
        assert(store.Retry("alice", "busy", "").IsNull());
    }
    {
        ArtifactStore store(path);
        assert(Get(store.Operation("alice", "export1"), "status") == "completed");
        assert(Get(store.Operation("alice", "interrupted-running"), "status") == "interrupted");
        assert(Get(store.Operation("alice", "interrupted-queued"), "error_code") == "EXPORT_INTERRUPTED");
        assert(store.ClaimExport().IsNull());
        assert(Get(store.Report("alice", Get(args, "report_id"), 1), "title") == "历史中文");
        assert(Get(store.Report("alice", Get(args, "report_id"), 2), "title") == "新修订");
        sqlite3* clock = nullptr;
        assert(sqlite3_open(path.c_str(), &clock) == SQLITE_OK);
        assert(sqlite3_exec(clock, "UPDATE exports SET expires=1 WHERE data IS NOT NULL", nullptr, nullptr, nullptr) ==
               SQLITE_OK);
        sqlite3_close(clock);
        Error("EXPORT_EXPIRED", [&] { store.ReadExport("alice", id, 0, 1); });
        assert(Get(store.Operation("alice", "export1"), "status") == "completed");
        assert(store.Report("alice", Get(args, "report_id"), 1)["blocks"].Size() == 1);
    }
    std::puts("[PASS] fixed revisions, durable export states, owner checks, cancellation, quota, chunks and expiry");
}
