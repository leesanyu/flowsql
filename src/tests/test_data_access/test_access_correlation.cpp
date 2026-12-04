// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <services/data_access/correlation.h>
#include <services/data_access/data_access_plugin.h>
#include <sqlite3.h>
#include <cassert>
#include <set>

using namespace flowsql;
using namespace flowsql::dataset;
using flowsql::access::Parse;

Json Input(const char* ref, const char* source, const std::vector<std::pair<const char*, const char*>>& rows) {
    auto input = Parse(
        R"({"fields":[{"field_id":"f0","name":"tenant","native_type":"int64","logical_type":"number","nullable":true},{"field_id":"f1","name":"entity","native_type":"int64","logical_type":"number","nullable":true}],"rows":[],"basis":{"complete":true,"source":{"source_ref":{"source_id":"","source_revision":"r1"}}}})");
    auto& a = input.GetAllocator();
    Set(input, "result_ref", ref, a);
    Set(input["basis"]["source"]["source_ref"], "source_id", source, a);
    for (const auto& [tenant, entity] : rows) {
        Value row(rapidjson::kArrayType);
        for (const auto* value : {tenant, entity}) {
            Value cell;
            if (value) {
                cell.SetObject();
                Set(cell, "type", "int64", a);
                Set(cell, "value", value, a);
            }
            row.PushBack(cell, a);
        }
        input["rows"].PushBack(row, a);
    }
    return input;
}
int main() {
    std::atomic_bool cancelled{false};
    access::CorrelationBudget budget{1000, 1024 * 1024, std::chrono::steady_clock::now() + std::chrono::seconds(30),
                                     &cancelled};
    auto left =
        Input("left", "orders", {{"1", "1"}, {"1", "1"}, {"2", "1"}, {"1", nullptr}, {"1", "9007199254740993"}});
    auto right =
        Input("right", "customers", {{"1", "1"}, {"1", "1"}, {"3", "1"}, {"1", nullptr}, {"1", "9007199254740992"}});
    auto request = Parse(
        R"({"operation":"inner_join","keys":[{"left_field_id":"f0","right_field_id":"f0"},{"left_field_id":"f1","right_field_id":"f1"}],"projection":[{"side":"left","field_id":"f0","as":"tenant"},{"side":"left","field_id":"f1","as":"order_entity"},{"side":"right","field_id":"f1","as":"customer_entity"}]})");
    const auto calculate = [&] { return access::Correlate(left, right, request, budget); };
    auto inner = calculate();
    assert(inner["rows"].Size() == 4);
    assert(inner["basis"]["correlation"]["unmatched_rows"][0].GetUint64() == 3);
    assert(inner["basis"]["correlation"]["unmatched_rows"][1].GetUint64() == 3);
    assert(inner["basis"]["complete"].GetBool());
    assert(!inner["basis"].HasMember("source"));
    assert(inner["basis"]["correlation"]["inputs"].Size() == 2);
    assert(inner["basis"]["correlation"]["inputs"][0]["basis"] == left["basis"]);
    assert(Get(inner["basis"]["field_lineage"][2], "input_result_ref") == "right");
    assert(Get(inner["basis"]["field_lineage"][2], "input_field_id") == "f1");
    assert(Get(inner["basis"]["correlation"], "key_semantics") == "unknown");
    Set(request, "operation", "left_join", request.GetAllocator());
    auto outer = calculate();
    assert(outer["rows"].Size() == 7 && outer["rows"][4][2].IsNull());
    // Independent SQL oracle preserves duplicate multiplicity, compound keys and NULL semantics.
    sqlite3* database = nullptr;
    assert(sqlite3_open(":memory:", &database) == SQLITE_OK);
    assert(sqlite3_exec(database,
                        "CREATE TABLE l(t INTEGER,k INTEGER); CREATE TABLE r(t INTEGER,k INTEGER);"
                        "INSERT INTO l VALUES(1,1),(1,1),(2,1),(1,NULL),(1,9007199254740993);"
                        "INSERT INTO r VALUES(1,1),(1,1),(3,1),(1,NULL),(1,9007199254740992);",
                        nullptr, nullptr, nullptr) == SQLITE_OK);
    const auto oracle = [&](const char* join) {
        sqlite3_stmt* statement = nullptr;
        const auto sql = std::string("SELECT l.t,l.k,r.k FROM l ") + join + " r ON l.t=r.t AND l.k=r.k";
        assert(sqlite3_prepare_v2(database, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK);
        std::multiset<std::string> result;
        while (sqlite3_step(statement) == SQLITE_ROW) {
            std::string row;
            for (int i = 0; i < 3; ++i)
                row += (sqlite3_column_type(statement, i) == SQLITE_NULL
                            ? "null"
                            : std::to_string(sqlite3_column_int64(statement, i))) +
                       ",";
            result.insert(row);
        }
        sqlite3_finalize(statement);
        return result;
    };
    const auto rows = [](const Value& value) {
        std::multiset<std::string> result;
        for (const auto& row : value["rows"].GetArray()) {
            std::string text;
            for (rapidjson::SizeType i = 0; i < 3; ++i) text += (row[i].IsNull() ? "null" : Get(row[i], "value")) + ",";
            result.insert(text);
        }
        return result;
    };
    assert(rows(inner) == oracle("INNER JOIN"));
    assert(rows(outer) == oracle("LEFT JOIN"));
    Set(request, "operation", "compare", request.GetAllocator());
    const auto compare = calculate();
    assert(compare["rows"].Size() == 10 && compare["fields"].Size() == 4);
    assert(rows(compare) == oracle("FULL OUTER JOIN"));
    assert(Get(compare["rows"][0][3], "value") == "both");
    assert(Get(compare["rows"][4][3], "value") == "left_only");
    assert(Get(compare["rows"][7][3], "value") == "right_only");
    assert(Get(compare["basis"]["field_lineage"][3], "calculation") == "match_state");
    sqlite3_close(database);

    const auto expect = [&](const char* code) {
        bool rejected = false;
        try {
            calculate();
        } catch (const AccessError& error) {
            rejected = error.code == code;
        }
        assert(rejected);
    };
    left["basis"]["complete"].SetBool(false);
    expect("CORRELATION_INCOMPLETE");
    left["basis"].RemoveMember("complete");
    expect("CORRELATION_INCOMPLETE");
    left["basis"].AddMember("complete", true, left.GetAllocator());
    Set(right["fields"][0], "native_type", "string", right.GetAllocator());
    expect("KEY_TYPE_MISMATCH");
    Set(right["fields"][0], "native_type", "int64", right.GetAllocator());
    Set(right["fields"][0], "semantics",
        Copy(Parse(R"({"unit":{"state":"declared","value":{"code":"ms"}}})"), right.GetAllocator()),
        right.GetAllocator());
    Set(left["fields"][0], "semantics",
        Copy(Parse(R"({"unit":{"state":"declared","value":{"code":"s"}}})"), left.GetAllocator()), left.GetAllocator());
    expect("KEY_SEMANTICS_MISMATCH");
    left["fields"][0].RemoveMember("semantics");
    right["fields"][0].RemoveMember("semantics");
    for (auto* input : {&left, &right})
        Set((*input)["fields"][0], "semantics",
            Copy(
                Parse(
                    R"({"time_semantics":{"state":"declared","value":{"kind":"instant","timezone":"UTC","unit":"ms"}}})"),
                input->GetAllocator()),
            input->GetAllocator());
    Set(right["fields"][0]["semantics"]["time_semantics"]["value"], "timezone", "Asia/Shanghai", right.GetAllocator());
    expect("KEY_SEMANTICS_MISMATCH");
    left["fields"][0].RemoveMember("semantics");
    right["fields"][0].RemoveMember("semantics");
    budget.max_rows = 3;
    expect("RESULT_LIMIT");
    budget.max_rows = 1000;
    budget.max_bytes = 20;
    expect("RESULT_LIMIT");
    budget.max_bytes = 1024 * 1024;
    cancelled = true;
    expect("CANCELLED");
    cancelled = false;
    budget.deadline = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    expect("TIMEOUT");
    budget.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);

    // An associated result remains an ordinary typed input; all previous bases survive.
    Set(inner, "result_ref", "joined", inner.GetAllocator());
    auto third = Input("third", "ownership", {{"1", "1"}});
    Set(request, "operation", "inner_join", request.GetAllocator());
    auto chained = access::Correlate(inner, third, request, budget);
    assert(chained["rows"].Size() == 4);
    assert(chained["basis"]["correlation"]["inputs"][0]["basis"] == inner["basis"]);
    auto empty = Input("empty", "empty_source", {});
    assert(access::Correlate(left, empty, request, budget)["rows"].Empty());
    Set(request, "operation", "left_join", request.GetAllocator());
    assert(access::Correlate(left, empty, request, budget)["rows"].Size() == left["rows"].Size());
    auto duplicates = Input("duplicates", "repeated", {{"1", "1"}, {"1", "1"}, {"1", "1"}});
    budget.max_rows = 6;
    bool limited = false;
    try {
        access::Correlate(duplicates, duplicates, request, budget);
    } catch (const AccessError& error) {
        limited = error.code == "RESULT_LIMIT";
    }
    assert(limited);  // Inputs fit, but the nine matching rows must fail without truncation.
    std::puts("[PASS] correlation SQL oracle, NULL/duplicates/precision, provenance, budgets and cancellation");
}
