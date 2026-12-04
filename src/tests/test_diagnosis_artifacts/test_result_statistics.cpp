// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <services/visualization/result_statistics.h>
#include <cassert>
#include <cmath>
#include <iostream>
using namespace flowsql;
using namespace flowsql::dataset;
Json Parse(const char* text) {
    Json d;
    d.Parse(text);
    assert(!d.HasParseError());
    return d;
}
Json Input(const char* rows) {
    auto d = Parse(
        R"({"fields":[{"field_id":"f0","name":"measure","logical_type":"number","native_type":"REAL","nullable":true},{"field_id":"f1","name":"denominator","logical_type":"number","native_type":"REAL","nullable":true}],"basis":{"source":{"source_ref":{"id":"owned"}},"scope":"complete"}})");
    auto r = Parse(rows);
    d.AddMember("rows", Copy(r["rows"], d.GetAllocator()), d.GetAllocator());
    Set(d, "result_ref", "input-result", d.GetAllocator());
    Set(d, "content_sha256", "input-digest", d.GetAllocator());
    return d;
}
Json Run(const Value& d, const char* c) {
    auto q = Parse(c);
    return visualization::CalculateResult(d, q, std::chrono::steady_clock::now() + std::chrono::seconds(5));
}
double At(const Value& d, size_t row, const char* field) {
    for (size_t i = 0; i < d["fields"].Size(); ++i)
        if (Get(d["fields"][i], "field_id") == field) return std::stod(Get(d["rows"][row][i], "value"));
    assert(false);
    return 0;
}
int main() {
    auto d = Input(
        R"({"rows":[[{"type":"int64","value":"1"},null],[{"type":"int64","value":"2"},null],[{"type":"int64","value":"3"},null],[{"type":"int64","value":"4"},null],[{"type":"int64","value":"100"},null],[null,null]]})");
    auto box = Run(d, R"({"kind":"box","field_id":"f0"})");
    assert(box["rows"].Size() == 2);
    assert(At(box, 0, "calc.q1") == 2);
    assert(At(box, 0, "calc.median") == 3);
    assert(At(box, 0, "calc.q3") == 4);
    assert(At(box, 0, "calc.lower") == 1);
    assert(At(box, 0, "calc.upper") == 4);
    assert(At(box, 1, "calc.outlier") == 100);
    assert(At(box, 1, "calc.row_id") == 4);
    assert(At(box, 0, "calc.sample_count") == 5);
    assert(At(box, 0, "calc.null_count") == 1);
    auto h = Input(
        R"({"rows":[[{"type":"int64","value":"0"},null],[{"type":"int64","value":"1"},null],[{"type":"int64","value":"2"},null],[{"type":"int64","value":"3"},null],[{"type":"int64","value":"4"},null],[null,null]]})");
    auto hist = Run(h, R"({"kind":"histogram","field_id":"f0","boundaries":[0,2,4]})");
    assert(hist["rows"].Size() == 2);
    assert(At(hist, 0, "calc.count") == 2);
    assert(At(hist, 1, "calc.count") == 3);
    assert(At(hist, 0, "calc.sample_count") == 5);
    assert(At(hist, 0, "calc.null_count") == 1);
    auto r = Input(
        R"({"rows":[[{"type":"int64","value":"2"},{"type":"int64","value":"5"}],[{"type":"int64","value":"3"},{"type":"int64","value":"5"}],[{"type":"int64","value":"0"},{"type":"int64","value":"5"}],[{"type":"int64","value":"1"},{"type":"int64","value":"0"}]]})");
    auto ratio = Run(r, R"({"kind":"ratio","field_id":"f0","denominator_field_id":"f1"})");
    assert(At(ratio, 0, "calc.ratio") == 0.4 && At(ratio, 1, "calc.ratio") == 0.6 && At(ratio, 2, "calc.ratio") == 0);
    assert(ratio["rows"][3][2].IsNull());
    assert(Canonical(r["rows"][0][0]) == Canonical(ratio["rows"][0][0]));
    auto empty = Input(R"({"rows":[]})");
    auto eb = Run(empty, R"({"kind":"box","field_id":"f0"})");
    assert(eb["rows"].Size() == 1);
    assert(At(eb, 0, "calc.sample_count") == 0);
    auto nulls = Input(R"({"rows":[[null,null]]})");
    auto nb = Run(nulls, R"({"kind":"box","field_id":"f0"})");
    assert(At(nb, 0, "calc.null_count") == 1);
    for (const auto* bad :
         {R"({"kind":"histogram","field_id":"f0","boundaries":[0,0,4]})", R"({"kind":"box","field_id":"absent"})"}) {
        bool rejected = false;
        try {
            Run(d, bad);
        } catch (const AccessError&) {
            rejected = true;
        }
        assert(rejected);
    }
    auto wrong = Input(R"({"rows":[[{"type":"string","value":"12"},null]]})");
    bool rejected = false;
    try {
        Run(wrong, R"({"kind":"box","field_id":"f0"})");
    } catch (const AccessError& e) {
        rejected = e.code == "UNSUPPORTED_TYPE";
    }
    assert(rejected);
    bool timed = false;
    try {
        auto c = Parse(R"({"kind":"box","field_id":"f0"})");
        visualization::CalculateResult(d, c, std::chrono::steady_clock::now());
    } catch (const AccessError& e) {
        timed = e.code == "TIMEOUT";
    }
    assert(timed);
    assert(Get(box["basis"]["calculation"], "input_result_ref") == "input-result");
    auto joined = Parse(Canonical(r).c_str());
    auto origin = Parse(
        R"({"inputs":[{"result_ref":"left-result","basis":{"scope":"complete"}},{"result_ref":"right-result","basis":{"scope":"complete"}}]})");
    joined["basis"].RemoveMember("source");
    joined["basis"].AddMember("correlation", Copy(origin, joined.GetAllocator()), joined.GetAllocator());
    auto old_lineage = Parse(
        R"({"items":[{"field_id":"f0","input_result_ref":"left-result","input_field_id":"f2","side":"left"},{"field_id":"f1","input_result_ref":"right-result","input_field_id":"f3","side":"right"}]})");
    joined["basis"].AddMember("field_lineage", Copy(old_lineage["items"], joined.GetAllocator()),
                              joined.GetAllocator());
    auto joined_ratio = Run(joined, R"({"kind":"ratio","field_id":"f0","denominator_field_id":"f1"})");
    assert(joined_ratio["basis"]["calculation"].HasMember("input_basis"));
    assert(joined_ratio["basis"]["calculation"]["input_basis"] == joined["basis"]);
    assert(joined_ratio["basis"]["field_lineage"].Size() == joined_ratio["fields"].Size());
    assert(Get(joined_ratio["basis"]["field_lineage"][0], "input_field_id") == "f0");
    const auto& calculated = joined_ratio["basis"]["field_lineage"][2];
    assert(Get(calculated, "field_id") == "calc.ratio" && Get(calculated, "calculation") == "ratio");
    assert(Canonical(calculated["input_field_ids"]) == R"(["f0","f1"])" && !calculated.HasMember("side"));
    assert(!joined_ratio["basis"].HasMember("source"));
    std::cout << "PASS deterministic ratio, histogram, type-7 box, provenance and rejection anchors\n";
}
