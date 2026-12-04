// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <services/diagnosis_workspace/evidence_service.h>
#include <cassert>
#include <iostream>
using namespace flowsql;
using namespace flowsql::dataset;
int main() {
    Json evidence;
    evidence.Parse(
        R"({"evidence_id":"saved","content_sha256":"digest","fields":[{"field_id":"f0","name":"entity","logical_type":"string"},{"field_id":"f1","name":"amount","logical_type":"number"},{"field_id":"f2","name":"exact","logical_type":"number"}],"rows":[[{"type":"string","value":"a"},{"type":"int64","value":"9007199254740993"},{"type":"decimal","value":"0.100000000000000001"}],[{"type":"string","value":"b"},null,{"type":"decimal","value":"0.200000000000000002"}]],"basis":{"scope":"complete"},"has_more":false})");
    int calls = 0;
    const workspace::ArtifactRead read = [&](const std::string& name, const Value& args) {
        assert(name == "get_evidence" && Get(args, "evidence_id") == "saved");
        ++calls;
        Json result;
        result.CopyFrom(evidence, result.GetAllocator());
        return result;
    };
    Json query;
    query.Parse(
        R"({"evidence_id":"saved","query":{"workflow":[{"type":"view","query":[{"op":"raw","fields":["f0","f1","f2"]}]}]}})");
    const auto raw = workspace::ComputeEvidence(query, read);
    assert(Get(raw["rows"][0][1], "value") == "9007199254740993");
    assert(raw["rows"][1][1].IsNull());
    assert(Get(raw["rows"][0][2], "value") == "0.100000000000000001");
    query.Parse(
        R"({"evidence_id":"saved","query":{"workflow":[{"type":"view","query":[{"op":"aggregate","groupBy":[],"measures":[{"field":"f2","agg":"sum","asFieldKey":"total"}]}]}]}})");
    const auto sum = workspace::ComputeEvidence(query, read);
    assert(Get(sum["rows"][0][0], "value") == "0.300000000000000003");
    assert(calls == 2 && raw["input_evidence_ids"].Size() == 1);
    query.Parse(
        R"({"evidence_id":"saved","query":{"workflow":[{"type":"filter","filters":[{"fid":"f0","rule":{"type":"comparison","op":"eq","value":"b"}}]},{"type":"view","query":[{"op":"raw","fields":["f0","f1"]}]}]}})");
    const auto filtered = workspace::ComputeEvidence(query, read);
    assert(filtered["rows"].Size() == 1 && filtered["rows"][0][1].IsNull());
    query.AddMember("rows", Value(rapidjson::kArrayType), query.GetAllocator());
    try {
        workspace::ComputeEvidence(query, read);
        assert(false);
    } catch (const AccessError& e) {
        assert(e.code == "INVALID_REQUEST" && calls == 3);
    }
    evidence["rows"][0][1].SetNull();
    query.Parse(
        R"({"evidence_id":"saved","query":{"workflow":[{"type":"view","query":[{"op":"raw","fields":["f1"]}]}]}})");
    const auto null_column = workspace::ComputeEvidence(query, read);
    assert(Get(null_column["fields"][0], "logical_type") == "number" && null_column["rows"][0][0].IsNull());
    Json source_basis;
    source_basis.Parse(
        R"({"source":{"source_ref":{"source_id":"dns","source_revision":"revision"},"description":{"fields":[{"field_id":"f0","name":"entity"},{"field_id":"f1","name":"amount"}]}},"effective_workflow":{"workflow":[{"type":"view","query":[{"op":"raw","fields":["f0","f1"]}]}]}})");
    evidence["basis"].CopyFrom(source_basis, evidence.GetAllocator());
    Json selection;
    selection.Parse(
        R"({"selection_id":"selection","report_id":"report","evidence_id":"saved","fields":["f0","f1"],"values":[{"type":"string","value":"b"},null]})");
    const workspace::ArtifactRead selection_read = [&](const std::string& name, const Value& args) {
        Json result;
        result.CopyFrom(name == "get_selection" ? selection : evidence, result.GetAllocator());
        return result;
    };
    query.Parse(R"({"selection_id":"selection"})");
    const auto bound = workspace::BindSelection(query, selection_read);
    assert(Get(bound, "selection_id") == "selection" && Get(bound, "evidence_id") == "saved");
    assert(bound.MemberCount() == 3 && !bound.HasMember("filters") && !bound.HasMember("source_ref"));
    selection.RemoveMember("report_id");
    const auto direct_binding = workspace::BindSelection(query, selection_read);
    assert(direct_binding.MemberCount() == 2 && !direct_binding.HasMember("report_id"));
    Set(selection, "report_id", "report", selection.GetAllocator());
    Json associated_basis;
    associated_basis.Parse(
        R"({"scope":"correlation","complete":true,"field_lineage":[{"field_id":"f0","input_result_ref":"left","input_field_id":"f2","side":"left"},{"field_id":"f1","input_result_ref":"right","input_field_id":"f3","side":"right"}],"correlation":{"operation":{"operation":"left_join","keys":[{"left_field_id":"f2","right_field_id":"f0"}]},"inputs":[{"result_ref":"left","basis":{"source":{"source_ref":{"source_id":"orders","source_revision":"old-orders"}}}},{"result_ref":"right","basis":{"source":{"source_ref":{"source_id":"customers","source_revision":"old-customers"}}}}]}})");
    evidence["basis"].CopyFrom(associated_basis, evidence.GetAllocator());
    const auto original_evidence = Canonical(evidence);
    const auto associated_selection = workspace::BindSelection(query, selection_read);
    assert(associated_selection == bound && Canonical(evidence) == original_evidence);
    query.Parse(
        R"({"evidence_id":"saved","query":{"workflow":[{"type":"filter","filters":[{"fid":"f0","rule":{"type":"comparison","op":"eq","value":"b"}}]},{"type":"view","query":[{"op":"raw","fields":["f0","f1","f2"]}]}]}})");
    const auto associated = workspace::ComputeEvidence(query, read);
    assert(associated["rows"].Size() == 1 && associated["rows"][0] == evidence["rows"][1]);
    assert(associated["basis"] == evidence["basis"] && Canonical(evidence) == original_evidence);
    assert(Get(associated, "content_sha256") == "digest" && Text(associated["input_evidence_ids"][0]) == "saved");
    std::cout << "PASS exact int64, NULL, decimal aggregation and F2-only read boundary\n";
}
