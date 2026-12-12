// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <services/diagnosis_artifacts/artifact_store.h>
#include <services/diagnosis_artifacts/display_validation.h>
#include <sys/wait.h>
#include <unistd.h>
#include <atomic>
#include <cassert>
#include <thread>

using namespace flowsql;
using namespace flowsql::dataset;
using namespace flowsql::artifacts;
Json Parse(const std::string& text) {
    Json d;
    d.Parse(text.data(), text.size());
    assert(!d.HasParseError());
    return d;
}
template <class F>
void Error(const std::string& code, F action) {
    bool rejected = false;
    try {
        action();
    } catch (const AccessError& e) {
        rejected = e.code == code;
    }
    assert(rejected);
}
void CheckStatisticalDisplays() {
    auto curves = Parse(R"({"fields":[{"field_id":"f0","logical_type":"string"},
        {"field_id":"f1","logical_type":"number"},{"field_id":"f2","logical_type":"number"},
        {"field_id":"f3","logical_type":"number"}],"rows":[
        [{"type":"string","value":"train"},{"type":"int64","value":"0"},{"type":"float64","value":"0"},{"type":"float64","value":"0"}],
        [{"type":"string","value":"train"},{"type":"int64","value":"1"},{"type":"float64","value":"0"},{"type":"float64","value":"1"}],
        [{"type":"string","value":"validation"},{"type":"int64","value":"0"},{"type":"float64","value":"0"},{"type":"float64","value":"0"}],
        [{"type":"string","value":"validation"},{"type":"int64","value":"1"},{"type":"float64","value":"0"},{"type":"float64","value":"1"}]],"basis":{}})");
    auto ordered = Parse(R"({"kind":"line","mapping":{"x":"f2","y":"f3","order":"f1"},
        "options":{"x_type":"value","line_step":"start"},
        "filters":[{"field_id":"f0","op":"eq","value":{"type":"string","value":"validation"}}],
        "controls":[{"control_id":"partition","kind":"filter","field_id":"f0","label":"分区","default":1,
          "options":[{"label":"train","value":{"type":"string","value":"train"}},
                     {"label":"validation","value":{"type":"string","value":"validation"}}]}]})");
    ValidateDisplay(ordered, curves);
    auto unordered = Parse(Canonical(ordered));
    unordered["mapping"].RemoveMember("order");
    Error("INVALID_CHART", [&] { ValidateDisplay(unordered, curves); });
    auto duplicate = Parse(Canonical(curves));
    duplicate["rows"].PushBack(Copy(duplicate["rows"][0], duplicate.GetAllocator()), duplicate.GetAllocator());
    Error("INVALID_CHART", [&] { ValidateDisplay(ordered, duplicate); });
    auto wrong = Parse(Canonical(ordered));
    wrong["controls"][0]["default"].SetUint(2);
    Error("INVALID_CHART", [&] { ValidateDisplay(wrong, curves); });
    auto histogram = Parse(R"({"kind":"histogram","mapping":{"lower":"f1","upper":"f2","count":"f3"},
        "filters":[{"field_id":"f0","op":"eq","value":{"type":"string","value":"varying"}}]})");
    auto bins = Parse(R"({"fields":[{"field_id":"f0","logical_type":"string"},{"field_id":"f1","logical_type":"number"},
        {"field_id":"f2","logical_type":"number"},{"field_id":"f3","logical_type":"number"}],"rows":[
        [{"type":"string","value":"varying"},{"type":"float64","value":"0"},{"type":"float64","value":"1"},{"type":"int64","value":"2"}],
        [{"type":"string","value":"constant"},{"type":"float64","value":"5"},{"type":"float64","value":"5"},{"type":"int64","value":"2"}]],
        "basis":{"calculation":{"parameters":{"kind":"histogram"}}}})");
    ValidateDisplay(histogram, bins);
    histogram.RemoveMember("filters");
    Error("INVALID_CHART", [&] { ValidateDisplay(histogram, bins); });
    auto timeline = Parse(R"({"kind":"scatter","mapping":{"x":"f0","y":"f1"},
        "options":{"x_type":"time","time_unit":"us","timezone":"Asia/Shanghai"}})");
    auto timed =
        Parse(R"({"fields":[{"field_id":"f0","logical_type":"string","native_type":"timestamp[us, tz=Asia/Shanghai]"},
        {"field_id":"f1","logical_type":"number"}],"rows":[
        [{"type":"string","value":"2026-12-12T00:00:00Z"},{"type":"float64","value":"0.5"}]],"basis":{}})");
    ValidateDisplay(timeline, timed);
    Set(timeline["options"], "time_unit", "ms", timeline.GetAllocator());
    Error("INVALID_CHART", [&] { ValidateDisplay(timeline, timed); });
}
int main() {
    CheckStatisticalDisplays();
    char directory[] = "/tmp/flowsql-artifact-store-XXXXXX";
    assert(mkdtemp(directory));
    const std::string path = std::string(directory) + "/artifacts.db";
    Quota quota;
    std::string evidence_id, manifest_id, report_id, selection_id;
    auto evidence_args = Parse(R"({"request_id":"e1","result_ref":"trusted"})");
    auto snapshot = Parse(R"({"evidence_kind":"data","fields":[{"field_id":"f0","native_type":"int64"}],
          "rows":[[{"type":"int64","value":"9223372036854775807"}],[null]],
          "basis":{"scope":"complete","source":{"description":{"meaning":"query-time meaning"}}}})");
    auto display_data = Parse(
        R"({"fields":[{"field_id":"x","logical_type":"string"},{"field_id":"y","logical_type":"number"}],"rows":[[{"type":"string","value":"a"},{"type":"int64","value":"2"}]],"basis":{}})");
    auto bar = Parse(R"({"kind":"bar","mapping":{"x":"x","y":"y"}})");
    ValidateDisplay(bar, display_data);
    display_data["rows"].PushBack(Copy(display_data["rows"][0], display_data.GetAllocator()),
                                  display_data.GetAllocator());
    Error("INVALID_CHART", [&] { ValidateDisplay(bar, display_data); });
    display_data["rows"].PopBack();
    Set(display_data["rows"][0][1], "type", "string", display_data.GetAllocator());
    Error("INVALID_CHART", [&] { ValidateDisplay(bar, display_data); });
    auto fake_box =
        Parse(R"({"kind":"box","mapping":{"group":"x","q1":"y","median":"y","q3":"y","lower":"y","upper":"y"}})");
    Error("INVALID_CHART", [&] { ValidateDisplay(fake_box, display_data); });
    Json report_args;
    {
        ArtifactStore store(path);
        auto saved = store.SaveEvidence("alice", evidence_args, snapshot, quota);
        evidence_id = Get(saved, "evidence_id");
        assert(Canonical(saved) == Canonical(store.SaveEvidence("alice", evidence_args, snapshot, quota)));
        assert(Get(store.Evidence("alice", evidence_id)["rows"][0][0], "value") == "9223372036854775807");
        Error("NOT_FOUND", [&] { store.Evidence("bob", evidence_id); });
        Error("NOT_FOUND", [&] { store.Operation("bob", "e1"); });
        auto changed = Parse(R"({"request_id":"e1","result_ref":"different"})");
        Error("REQUEST_CONFLICT", [&] { store.SaveEvidence("alice", changed, snapshot, quota); });
        auto manifest = Parse(
            R"({"evidence_kind":"analysis_manifest","fields":[],"rows":[],"basis":{"scope":"analysis_manifest"}})");
        manifest_id =
            Get(store.SaveEvidence("alice", Parse(R"({"request_id":"m1","result_ref":"m"})"), manifest, quota),
                "evidence_id");
        report_args = Parse(R"({"request_id":"r1","expected_revision":0,"report":{"title":"历史",
          "context":{"revision":"ctx1","purpose":"generic","observation":"historical"},"evidence_ids":[],
          "blocks":[{"block_id":"b1","kind":"table","evidence_id":"","mapping":{},"fields":["f0"]}],
          "findings":[{"finding_id":"f1","observation":"verified","evidence_ids":[],"claims":[{"evidence_id":"","row":0,"field_id":"f0","value":{"type":"int64","value":"9223372036854775807"}}]}],"author":{"kind":"program"}}})");
        auto& r = report_args["report"];
        r["evidence_ids"].PushBack(Value(evidence_id.c_str(), report_args.GetAllocator()), report_args.GetAllocator());
        Set(r["blocks"][0], "evidence_id", evidence_id, report_args.GetAllocator());
        auto selection_declaration = Parse(R"({"evidence_id":"","source_field":"f0","target_field":"f0",
             "lookup":{"evidence_id":"","source_field":"f0","target_field":"f0"}})");
        Set(selection_declaration, "evidence_id", evidence_id, selection_declaration.GetAllocator());
        Set(selection_declaration["lookup"], "evidence_id", evidence_id, selection_declaration.GetAllocator());
        Set(r["blocks"][0], "selection", Copy(selection_declaration, report_args.GetAllocator()),
            report_args.GetAllocator());
        Set(r["findings"][0]["claims"][0], "evidence_id", evidence_id, report_args.GetAllocator());
        auto invalid_reference = Parse(Canonical(report_args));
        Set(invalid_reference, "request_id", "invalid-reference", invalid_reference.GetAllocator());
        Set(invalid_reference["report"]["blocks"][0]["selection"], "evidence_id", "not-listed",
            invalid_reference.GetAllocator());
        Error("INVALID_EVIDENCE", [&] { store.SaveReport("alice", invalid_reference, quota); });
        auto invalid_field = Parse(Canonical(report_args));
        Set(invalid_field, "request_id", "invalid-field", invalid_field.GetAllocator());
        Set(invalid_field["report"]["blocks"][0]["selection"]["lookup"], "target_field", "missing",
            invalid_field.GetAllocator());
        Error("INVALID_FIELD", [&] { store.SaveReport("alice", invalid_field, quota); });
        auto receipt = store.SaveReport("alice", report_args, quota);
        report_id = Get(receipt, "report_id");
        assert(receipt["revision"].GetUint64() == 1);
        auto select =
            Parse(R"({"request_id":"select1","report_id":"","report_revision":1,"block_id":"b1","rows":[0]})");
        Set(select, "report_id", report_id, select.GetAllocator());
        auto selection_receipt = store.SaveSelection("alice", select, quota);
        selection_id = Get(selection_receipt, "selection_id");
        auto selection = store.Selection("alice", selection_id);
        assert(Get(selection, "context_revision") == "ctx1");
        assert(Get(selection["values"][0], "value") == "9223372036854775807");
        assert(selection["rows"][0].GetUint64() == 0);
        assert(Canonical(store.SaveSelection("alice", select, quota)) == Canonical(selection_receipt));
        Error("NOT_FOUND", [&] { store.Selection("bob", Get(selection_receipt, "selection_id")); });
        auto invalid_select = Parse(Canonical(select));
        Set(invalid_select, "request_id", "bad-row", invalid_select.GetAllocator());
        invalid_select["rows"][0].SetUint64(99);
        Error("INVALID_SELECTION", [&] { store.SaveSelection("alice", invalid_select, quota); });
        auto forged = Parse(Canonical(report_args));
        Set(forged, "request_id", "forged", forged.GetAllocator());
        Set(forged["report"]["findings"][0]["claims"][0]["value"], "value", "7", forged.GetAllocator());
        Error("CLAIM_MISMATCH", [&] { store.SaveReport("alice", forged, quota); });
        auto wrong = Parse(Canonical(report_args));
        Set(wrong, "request_id", "manifest-table", wrong.GetAllocator());
        wrong["report"]["evidence_ids"].PushBack(Value(manifest_id.c_str(), wrong.GetAllocator()),
                                                 wrong.GetAllocator());
        Set(wrong["report"]["blocks"][0], "evidence_id", manifest_id, wrong.GetAllocator());
        Error("MANIFEST_NOT_DATA", [&] { store.SaveReport("alice", wrong, quota); });
        auto denied = Parse(R"({"request_id":"denied","result_ref":"trusted","input_evidence_ids":[]})");
        denied["input_evidence_ids"].PushBack(Value(evidence_id.c_str(), denied.GetAllocator()), denied.GetAllocator());
        Error("NOT_FOUND", [&] { store.SaveEvidence("bob", denied, snapshot, quota); });
        auto limited = Parse(R"({"request_id":"limited","result_ref":"trusted"})");
        Error("ARTIFACT_QUOTA", [&] { store.SaveEvidence("alice", limited, snapshot, Quota{1, 10000}); });
        assert(store.Retry("alice", "limited", "").IsNull());
        assert(store.List("alice", "evidence", 0, 100)["items"].Size() == 2);
        // Inject an actual SQLite failure after the artifact INSERT, before its receipt.
        sqlite3* fault = nullptr;
        assert(sqlite3_open(path.c_str(), &fault) == SQLITE_OK);
        assert(sqlite3_exec(
                   fault,
                   "CREATE TRIGGER reject_receipt BEFORE INSERT ON receipts BEGIN SELECT RAISE(ABORT,'fixture'); END",
                   nullptr, nullptr, nullptr) == SQLITE_OK);
        Error("ARTIFACT_STATE_ERROR", [&] { store.SaveEvidence("alice", limited, snapshot, quota); });
        assert(store.Retry("alice", "limited", "").IsNull());
        assert(store.List("alice", "evidence", 0, 100)["items"].Size() == 2);
        assert(sqlite3_exec(fault, "DROP TRIGGER reject_receipt", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(fault);
        assert(!store.SaveEvidence("alice", limited, snapshot, quota).IsNull());
        auto parallel = Parse(R"({"request_id":"parallel","result_ref":"trusted"})");
        std::string parallel_ids[2];
        auto save = [&](size_t index) {
            parallel_ids[index] = Get(store.SaveEvidence("alice", parallel, snapshot, quota), "evidence_id");
        };
        std::thread save_a(save, 0), save_b(save, 1);
        save_a.join();
        save_b.join();
        assert(!parallel_ids[0].empty() && parallel_ids[0] == parallel_ids[1]);
        assert(store.List("alice", "evidence", 0, 100)["items"].Size() == 4);
        Error("ARTIFACT_QUOTA", [&] {
            store.SaveEvidence("alice", Parse(R"({"request_id":"object-limit","result_ref":"t"})"), snapshot,
                               Quota{268435456, 4});
        });
        auto update = Parse(Canonical(report_args));
        Set(update, "report_id", report_id, update.GetAllocator());
        update["expected_revision"].SetUint64(1);
        std::atomic<int> accepted{0}, conflicts{0};
        auto edit = [&](const char* request) {
            auto args = Parse(Canonical(update));
            Set(args, "request_id", request, args.GetAllocator());
            try {
                store.SaveReport("alice", args, quota);
                ++accepted;
            } catch (const AccessError& e) {
                assert(e.code == "REVISION_CONFLICT");
                ++conflicts;
            }
        };
        std::thread first(edit, "edit-a"), second(edit, "edit-b");
        first.join();
        second.join();
        assert(accepted == 1 && conflicts == 1);
        assert(store.Report("alice", report_id)["revision"].GetUint64() == 2);
        const auto page = store.List("alice", "report", 0, 1);
        assert(page["items"].Size() == 1 && page["has_more"].GetBool());
        assert(Get(page["items"][0], "title") == "历史");
        assert(Get(page["items"][0], "report_id") == report_id);
        assert(page["items"][0]["revision"].GetUint64() == 1);
        assert(page["items"][0]["saved_at_ms"].GetInt64() ==
               store.Report("alice", report_id, 1)["saved_at_ms"].GetInt64());
        assert(!page["items"][0].HasMember("blocks"));
        const auto next = store.List("alice", "report", 1, 1);
        assert(next["items"].Size() == 1 && !next["has_more"].GetBool());
        assert(next["items"][0]["revision"].GetUint64() == 2);
        assert(store.List("bob", "report", 0, 1)["items"].Empty());

        assert(store.Report("alice", report_id, 1)["revision"].GetUint64() == 1);
        assert(Get(store.Selection("alice", selection_id), "context_revision") == "ctx1");
        assert(Canonical(store.Operation("alice", "r1")) == Canonical(receipt));
    }
    // A process dies with a staged object and receipt before COMMIT. Recovery
    // must publish neither record, even when it bypasses normal destructors.
    const auto child = fork();
    assert(child >= 0);
    if (child == 0) {
        sqlite3* interrupted = nullptr;
        assert(sqlite3_open(path.c_str(), &interrupted) == SQLITE_OK);
        assert(sqlite3_exec(interrupted,
                            "BEGIN IMMEDIATE; INSERT INTO artifacts VALUES('interrupted','alice','evidence',1,'{}',2);"
                            "INSERT INTO receipts VALUES('alice','interrupted','digest','{}');",
                            nullptr, nullptr, nullptr) == SQLITE_OK);
        _exit(0);
    }
    int status = 0;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    {
        ArtifactStore store(path);
        Error("NOT_FOUND", [&] { store.Evidence("alice", "interrupted"); });
        Error("NOT_FOUND", [&] { store.Operation("alice", "interrupted"); });
        assert(store.Report("alice", report_id)["revision"].GetUint64() == 2);
        assert(Get(store.Evidence("alice", evidence_id)["basis"]["source"]["description"], "meaning") ==
               "query-time meaning");
        assert(Get(store.SaveReport("alice", report_args, quota), "report_id") == report_id);
        Error("NOT_FOUND", [&] { store.Report("bob", report_id); });
    }
    {
        ArtifactStore store(path + ".series");
        auto batch = Parse(
            R"({"evidence_kind":"data","fields":[{"field_id":"x","logical_type":"number"},{"field_id":"series","logical_type":"string"}],"rows":[],"basis":{"scope":"complete"}})");
        auto args = Parse(R"({"request_id":"many-rows","result_ref":"trusted"})");
        for (int i = 0; i < 200; ++i) {
            auto row = Parse("{\"r\":[{\"type\":\"int64\",\"value\":\"" + std::to_string(i) +
                             "\"},{\"type\":\"string\",\"value\":\"same\"}]}");
            batch["rows"].PushBack(Copy(row["r"], batch.GetAllocator()), batch.GetAllocator());
        }
        const auto saved = store.SaveEvidence("alice", args, batch, quota);
        auto report = Parse(
            R"({"request_id":"many-report","expected_revision":0,"report":{"title":"many","context":{"revision":"many","purpose":"selection budget","observation":"historical"},"evidence_ids":[],"blocks":[{"block_id":"line","kind":"line","mapping":{"x":"x","y":"x","series":"series"},"evidence_id":""}],"findings":[],"author":{"kind":"program"}}})");
        report["report"]["evidence_ids"].PushBack(Value(Get(saved, "evidence_id").c_str(), report.GetAllocator()),
                                                  report.GetAllocator());
        Set(report["report"]["blocks"][0], "evidence_id", Get(saved, "evidence_id"), report.GetAllocator());
        const auto published = store.SaveReport("alice", report, quota);
        auto selection =
            Parse(R"({"request_id":"many-selection","report_id":"","report_revision":1,"block_id":"line","rows":[]})");
        Set(selection, "report_id", Get(published, "report_id"), selection.GetAllocator());
        for (int i = 0; i < 200; ++i) selection["rows"].PushBack(i, selection.GetAllocator());
        const auto receipt = store.SaveSelection("alice", selection, quota);
        assert(store.Selection("alice", Get(receipt, "selection_id"))["series"].Size() == 1);
        for (size_t i = 0; i < batch["rows"].Size(); ++i)
            Set(batch["rows"][i][1], "value", std::to_string(i), batch.GetAllocator());
        Set(args, "request_id", "distinct-series", args.GetAllocator());
        const auto distinct = store.SaveEvidence("alice", args, batch, quota);
        Set(report, "request_id", "distinct-report", report.GetAllocator());
        report["report"]["evidence_ids"][0].SetString(Get(distinct, "evidence_id").c_str(), report.GetAllocator());
        Set(report["report"]["blocks"][0], "evidence_id", Get(distinct, "evidence_id"), report.GetAllocator());
        const auto distinct_report = store.SaveReport("alice", report, quota);
        Set(selection, "request_id", "too-many-series", selection.GetAllocator());
        Set(selection, "report_id", Get(distinct_report, "report_id"), selection.GetAllocator());
        Error("ARTIFACT_LIMIT", [&] { store.SaveSelection("alice", selection, quota); });
        assert(store.Retry("alice", "too-many-series", "").IsNull());
    }
    {
        ArtifactStore store(std::string(directory) + "/direct.db");
        const auto data = store.SaveEvidence("alice", evidence_args, snapshot, quota);
        auto select = Parse(R"({"request_id":"direct","evidence_id":"","rows":[0,1]})");
        Set(select, "evidence_id", Get(data, "evidence_id"), select.GetAllocator());
        const auto receipt = store.SaveSelection("alice", select, quota);
        const auto selected = store.Selection("alice", Get(receipt, "selection_id"));
        assert(Get(selected["values"][0], "value") == "9223372036854775807");
        assert(selected["values"][1].IsNull());
        assert(!selected.HasMember("report_id") && !selected.HasMember("context_revision") &&
               !selected.HasMember("block_id"));
        assert(store.List("alice", "report", 0, 10)["items"].Empty());
        assert(Canonical(store.SaveSelection("alice", select, quota)) == Canonical(receipt));
        Error("NOT_FOUND", [&] { store.SaveSelection("bob", select, quota); });
        auto invalid = Parse(Canonical(select));
        Set(invalid, "request_id", "invalid-fields", invalid.GetAllocator());
        invalid.AddMember("fields", Copy(Parse(R"(["unknown"])"), invalid.GetAllocator()), invalid.GetAllocator());
        Error("INVALID_FIELD", [&] { store.SaveSelection("alice", invalid, quota); });
    }
    std::puts("[PASS] atomic rollback, durable receipts, claims, ownership, quotas and concurrent immutable revisions");
}
