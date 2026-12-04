// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <framework/interfaces/imetadata_description.h>
#include <httplib.h>
#include <rapidjson/pointer.h>
#include <services/data_access/access_store.h>
#include <services/data_access/data_access_plugin.h>
#include <services/database/database_plugin.h>
#include <services/diagnosis_artifacts/artifact_plugin.h>
#include <unistd.h>
#include <cassert>
#include <fstream>
#include <thread>

using namespace flowsql;
using namespace flowsql::dataset;
Json Parse(const std::string& text) { return access::Parse(text); }
void CheckSchemaReferences(const Value& value, const Value& root) {
    if (value.IsArray()) {
        for (const auto& item : value.GetArray()) CheckSchemaReferences(item, root);
    } else if (value.IsObject()) {
        if (value.HasMember("$ref")) {
            const auto reference = Get(value, "$ref");
            assert(reference.rfind("#/definitions/", 0) == 0);
            assert(rapidjson::Pointer(reference.substr(1).c_str()).Get(root));
        }
        for (const auto& member : value.GetObject()) CheckSchemaReferences(member.value, root);
    }
}
class MetadataFixture : public IMetadataDescription {
 public:
    std::string meaning = "original meaning " + std::string(2000, 'x');
    int Describe(const char*, std::string* response) override {
        Json d(rapidjson::kObjectType);
        Value data(rapidjson::kObjectType);
        Set(data, "meaning", meaning, d.GetAllocator());
        data.AddMember(
            "description",
            Copy(Parse(R"({"state":"missing","origin":"none","document":null,"notes":null})"), d.GetAllocator()),
            d.GetAllocator());
        data.AddMember("context", Value(rapidjson::kObjectType), d.GetAllocator());
        d.AddMember("data", data, d.GetAllocator());
        *response = Encode(d);
        return 0;
    }
    int SaveChannel(const char*, std::string*) override { return -1; }
    int SaveOperator(const char*, std::string*) override { return -1; }
};
class ObservedGateway : public IAccessGateway {
 public:
    IAccessGateway* real = nullptr;
    std::string fault;
    std::vector<std::string> calls;
    Json Invoke(const std::string& principal, const std::string& tool, const Value& args) override {
        calls.push_back(tool);
        auto result = real->Invoke(principal, tool, args);
        if (tool == "read_result" && !fault.empty()) {
            if (fault == "digest") Set(result, "content_sha256", "forged", result.GetAllocator());
            if (fault == "partial") {
                result["rows"].PopBack();
                result["row_json"].PopBack();
            }
            if (fault == "type") {
                Set(result["rows"][0][0], "value", "9223372036854775808", result.GetAllocator());
                result["row_json"][0].SetString(Canonical(result["rows"][0]).c_str(), result.GetAllocator());
                std::string material = Get(result, "integrity_header") + "\n";
                for (const auto& row : result["row_json"].GetArray()) material += Text(row) + "\n";
                Set(result, "content_sha256", Hash(material), result.GetAllocator());
            }
        }
        return result;
    }
};
class Querier : public IQuerier {
 public:
    database::DatabasePlugin database;
    MetadataFixture metadata;
    ObservedGateway gateway;
    IAccessToolModule* module = nullptr;
    int Traverse(const Guid& iid, fntraverse visit) override {
        auto* p = First(iid);
        return p ? visit(p) : 0;
    }
    void* First(const Guid& iid) override {
        const auto same = [&](const Guid& other) { return std::memcmp(&iid, &other, sizeof(Guid)) == 0; };
        if (same(IID_ACCESS_GATEWAY)) return &gateway;
        if (same(IID_ACCESS_TOOL_MODULE)) return module;
        if (same(IID_ACCESS_WEB_MODULE)) return dynamic_cast<IAccessWebModule*>(module);
        if (same(IID_METADATA_DESCRIPTION)) return &metadata;
        if (same(IID_DATABASE_FACTORY)) return static_cast<IDatabaseFactory*>(&database);
        if (same(IID_DATABASE_CHANNEL_LEASE_PROVIDER)) return static_cast<IDatabaseChannelLeaseProvider*>(&database);
        if (same(IID_CHANNEL_DATASET_DESCRIPTOR)) return static_cast<IChannelDatasetDescriptor*>(&database);
        return nullptr;
    }
};
int main() {
    char fixture[] = "/tmp/flowsql-artifact-contract-XXXXXX";
    assert(mkdtemp(fixture));
    const std::string root = fixture;
    const auto source_root = std::string(FLOWSQL_SOURCE_DIR);
    const auto access_state = root + "/access.db";
    Querier querier;
    access::DataAccessPlugin access_plugin;
    artifacts::ArtifactPlugin artifacts;
    querier.gateway.real = &access_plugin;
    querier.module = &artifacts;
    assert(querier.database.Option(("type=sqlite;name=fixture;path=" + root + "/source.db").c_str()) == 0);
    assert(querier.database.Load(&querier) == 0 && querier.database.Start() == 0);
    auto channel = querier.database.AcquireChannel("sqlite", "fixture");
    assert(channel->ExecuteSql("CREATE TABLE measurements(id INTEGER,value REAL)") >= 0);
    assert(channel->ExecuteSql("INSERT INTO measurements VALUES(1,12.5),(2,NULL)") >= 0);
    channel.reset();
    assert(setenv("FLOWSQL_ARTIFACT_TEST_ALICE", "artifact-alice-fixture-token-at-least-32", 1) == 0);
    assert(setenv("FLOWSQL_ARTIFACT_TEST_BOB", "artifact-bob-fixture-token-at-least-32", 1) == 0);
    assert(setenv("FLOWSQL_ARTIFACT_TEST_VIEWER", "artifact-viewer-fixture-token-at-least-32", 1) == 0);
    std::ofstream(root + "/policy.json")
        << R"({"subjects":[{"principal":"alice","token_env":"FLOWSQL_ARTIFACT_TEST_ALICE","sources":[{"locator":{"kind":"database_table","type":"sqlite","name":"fixture","schema":"main","table":"measurements"},"operations":["query"]}]},{"principal":"bob","token_env":"FLOWSQL_ARTIFACT_TEST_BOB","sources":[]},{"principal":"viewer","token_env":"FLOWSQL_ARTIFACT_TEST_VIEWER","sources":[]}]})";
    httplib::Server reserve;
    const int port = reserve.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread reserved([&] { reserve.listen_after_bind(); });
    reserve.wait_until_ready();
    reserve.stop();
    reserved.join();
    auto options = Parse("{}");
    auto& oa = options.GetAllocator();
    options.AddMember("port", port, oa);
    Set(options, "policy_file", root + "/policy.json", oa);
    Set(options, "contract_file", source_root + "/../config/agent-data-access/api.schema.json", oa);
    Set(options, "state_path", access_state, oa);
    auto origins = Parse(R"({"origins":["http://localhost:19201"]})");
    options.AddMember("browser_origins", Copy(origins["origins"], oa), oa);
    assert(access_plugin.Option(Encode(options).c_str()) == 0);
    auto artifact_options = Parse(
        R"({"subjects":[{"principal":"alice","permissions":["read","write"]},{"principal":"bob","permissions":["read","write"]},{"principal":"viewer","permissions":["read"]}]})");
    Set(artifact_options, "state_path", root + "/artifacts.db", artifact_options.GetAllocator());
    Set(artifact_options, "contract_file", source_root + "/../config/diagnosis-artifacts/api.schema.json",
        artifact_options.GetAllocator());
    std::ofstream(root + "/artifacts.json") << Encode(artifact_options);
    assert(artifacts.Option(("config_file=" + root + "/artifacts.json").c_str()) == 0);
    // Published tool schemas must fit a real host without unrelated definitions.
    // Every retained reference still resolves to the original complete definition.
    const auto tools = artifacts.Tools("alice");
    std::ifstream contract_file(source_root + "/../config/diagnosis-artifacts/api.schema.json");
    const auto contract = Parse(std::string(std::istreambuf_iterator<char>(contract_file), {}));
    size_t input_bytes = 0;
    for (const auto& tool : tools.GetArray()) {
        input_bytes += Encode(tool["inputSchema"]).size();
        for (const auto* key : {"inputSchema", "outputSchema"}) {
            const auto& schema = tool[key];
            CheckSchemaReferences(schema, schema);
            if (schema.HasMember("definitions")) {
                for (const auto& definition : schema["definitions"].GetObject())
                    assert(Canonical(definition.value) == Canonical(contract["definitions"][definition.name]));
            }
        }
        if (Get(tool, "name") == "get_report") assert(!tool["inputSchema"].HasMember("definitions"));
        if (Get(tool, "name") == "save_report") assert(tool["inputSchema"]["definitions"].HasMember("report"));
    }
    assert(input_bytes < 40000);
    assert(access_plugin.Load(&querier) == 0 && artifacts.Load(&querier) == 0);
    assert(artifacts.Start() == 0 && access_plugin.Start() == 0);
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(10);
    const auto call = [&](const char* name, const Value& args, int expected = 200,
                          const std::string& principal = "alice", bool browser = false) {
        Json body(rapidjson::kObjectType);
        auto& a = body.GetAllocator();
        Set(body, "name", name, a);
        body.AddMember("arguments", Copy(args, a), a);
        const auto token = "artifact-" + principal + "-fixture-token-at-least-32";
        httplib::Headers headers{{"Authorization", "Bearer " + token}};
        if (browser) headers.emplace("Origin", "http://localhost:19201");
        auto response = client.Post("/data-access/call", headers, Encode(body), "application/json");
        if (!response || response->status != expected)
            std::fprintf(stderr, "%s expected %d got %d: %s\n", name, expected, response ? response->status : 0,
                         response ? response->body.c_str() : "transport");
        assert(response && response->status == expected);
        return Parse(response->body);
    };
    auto sources = call("list_sources", Parse("{}"));
    auto query = Parse(
        R"({"request_id":"query","result_ttl_ms":1000,"workflow":[{"type":"view","query":[{"op":"raw","fields":["f0","f1"]}]}]})");
    // TTL belongs to deployment policy, never a caller override.
    query.RemoveMember("result_ttl_ms");
    query.AddMember("source_ref", Copy(sources["sources"][0]["source_ref"], query.GetAllocator()),
                    query.GetAllocator());
    auto submitted = call("query", query);
    auto wait_args = Parse("{}");
    Set(wait_args, "operation_id", Get(submitted, "operation_id"), wait_args.GetAllocator());
    Json completed;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        completed = call("get_operation", wait_args);
        assert(std::chrono::steady_clock::now() < deadline);
        if (Get(completed, "status") != "completed") usleep(10000);
    } while (Get(completed, "status") != "completed");
    auto derive = Parse(R"({"request_id":"derive-box","calculation":{"kind":"box","field_id":"f1"}})");
    Set(derive, "result_ref", Get(completed, "result_ref"), derive.GetAllocator());
    const auto derived = call("derive_result", derive);
    assert(Get(derived, "status") == "completed" && Get(derived, "kind") == "calculation");
    assert(Canonical(call("derive_result", derive)) == Canonical(derived));
    assert(Get(call("derive_result", derive, 404, "bob")["error"], "code") == "NOT_FOUND");
    auto changed_derive = Parse(Canonical(derive));
    Set(changed_derive["calculation"], "kind", "histogram", changed_derive.GetAllocator());
    auto boundaries = Parse(R"({"v":[0,20]})");
    changed_derive["calculation"].AddMember("boundaries", Copy(boundaries["v"], changed_derive.GetAllocator()),
                                            changed_derive.GetAllocator());
    assert(Get(call("derive_result", changed_derive, 409)["error"], "code") == "REQUEST_CONFLICT");
    auto derived_save = Parse(R"({"request_id":"save-derived"})");
    Set(derived_save, "result_ref", Get(derived, "result_ref"), derived_save.GetAllocator());
    const auto derived_saved = call("save_evidence", derived_save);
    auto derived_read = Parse("{}");
    Set(derived_read, "evidence_id", Get(derived_saved, "evidence_id"), derived_read.GetAllocator());
    const auto derived_data = call("get_evidence", derived_read);
    assert(Get(derived_data["basis"]["calculation"], "input_result_ref") == Get(completed, "result_ref"));
    assert(Get(derived_data["fields"][0], "field_id") == "calc.group");
    auto save_args = Parse("{}");
    Set(save_args, "request_id", "save-data", save_args.GetAllocator());
    Set(save_args, "result_ref", Get(completed, "result_ref"), save_args.GetAllocator());
    const auto original_meaning = querier.metadata.meaning;
    querier.metadata.meaning = "changed before copy";
    querier.gateway.calls.clear();
    auto saved = call("save_evidence", save_args);
    assert((querier.gateway.calls ==
            std::vector<std::string>{"acquire_result_lease", "read_result", "release_result_lease"}));
    auto aggregate = Parse(
        R"({"request_id":"aggregate","workflow":[{"type":"view","query":[{"op":"aggregate","groupBy":[],"measures":[{"field":"f1","agg":"sum","asFieldKey":"total"},{"field":"*","agg":"count","asFieldKey":"count"}]}]}]})");
    aggregate.AddMember("source_ref", Copy(sources["sources"][0]["source_ref"], aggregate.GetAllocator()),
                        aggregate.GetAllocator());
    auto aggregate_op = call("query", aggregate);
    auto aggregate_wait = Parse("{}");
    Set(aggregate_wait, "operation_id", Get(aggregate_op, "operation_id"), aggregate_wait.GetAllocator());
    Json aggregate_result;
    do {
        aggregate_result = call("get_operation", aggregate_wait);
        if (Get(aggregate_result, "status") != "completed") usleep(1000);
    } while (Get(aggregate_result, "status") != "completed" && std::chrono::steady_clock::now() < deadline);
    assert(Get(aggregate_result, "status") == "completed");
    auto aggregate_save = Parse(R"({"request_id":"save-aggregate"})");
    Set(aggregate_save, "result_ref", Get(aggregate_result, "result_ref"), aggregate_save.GetAllocator());
    auto aggregate_saved = call("save_evidence", aggregate_save);
    auto aggregate_read = Parse("{}");
    Set(aggregate_read, "evidence_id", Get(aggregate_saved, "evidence_id"), aggregate_read.GetAllocator());
    auto totals = call("get_evidence", aggregate_read);
    assert(Get(totals["fields"][0], "logical_type") == "number" && Get(totals["fields"][0], "native_type").empty());
    assert(Get(totals["rows"][0][0], "value") == "12.5" && Get(totals["rows"][0][1], "value") == "2");
    auto read = Parse("{}");
    Set(read, "evidence_id", Get(saved, "evidence_id"), read.GetAllocator());
    auto data = call("get_evidence", read);
    assert(Get(data, "evidence_kind") == "data" && data["total_rows"].GetUint64() == 2);
    assert(Get(data["basis"]["source"]["description"]["semantics"], "meaning") == original_meaning);
    assert(Get(data["rows"][0][1], "value") == "12.5" && data["rows"][1][1].IsNull());
    auto correlate = Parse(
        R"({"request_id":"associate-evidence","operation":"left_join","keys":[{"left_field_id":"f0","right_field_id":"f0"}],"projection":[{"side":"left","field_id":"f0","as":"identity"},{"side":"right","field_id":"f1","as":"related_value"}]})");
    Set(correlate, "left_result_ref", Get(completed, "result_ref"), correlate.GetAllocator());
    Set(correlate, "right_result_ref", Get(completed, "result_ref"), correlate.GetAllocator());
    const auto associated = call("correlate_results", correlate);
    auto associate_wait = Parse("{}");
    Set(associate_wait, "operation_id", Get(associated, "operation_id"), associate_wait.GetAllocator());
    const auto association_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    Json association;
    do {
        association = call("get_operation", associate_wait);
        assert(std::chrono::steady_clock::now() < association_deadline);
        assert(Get(association, "status") != "failed");
        if (Get(association, "status") != "completed") usleep(1000);
    } while (Get(association, "status") != "completed");
    auto association_save = Parse(R"({"request_id":"save-associated","input_evidence_ids":[]})");
    Set(association_save, "result_ref", Get(association, "result_ref"), association_save.GetAllocator());
    association_save["input_evidence_ids"].PushBack(
        Value(Get(saved, "evidence_id").c_str(), association_save.GetAllocator()), association_save.GetAllocator());
    const auto association_saved = call("save_evidence", association_save);
    auto association_read = Parse("{}");
    Set(association_read, "evidence_id", Get(association_saved, "evidence_id"), association_read.GetAllocator());
    const auto association_data = call("get_evidence", association_read);
    assert(association_data["rows"] == data["rows"]);
    assert(association_data["basis"]["correlation"]["inputs"].Size() == 2);
    assert(Get(association_data["basis"]["field_lineage"][1], "side") == "right");
    assert(!association_data["basis"].HasMember("source"));
    const auto original_association = Canonical(association_data);
    {
        auto associated_derive = Parse(
            R"({"request_id":"derive-associated","calculation":{"kind":"ratio","field_id":"f1","denominator_field_id":"f0"}})");
        Set(associated_derive, "result_ref", Get(association, "result_ref"), associated_derive.GetAllocator());
        const auto associated_derived = call("derive_result", associated_derive);
        auto derived_save = Parse(R"({"request_id":"save-associated-derived"})");
        Set(derived_save, "result_ref", Get(associated_derived, "result_ref"), derived_save.GetAllocator());
        const auto derived_saved = call("save_evidence", derived_save);
        auto derived_read = Parse("{}");
        Set(derived_read, "evidence_id", Get(derived_saved, "evidence_id"), derived_read.GetAllocator());
        const auto derived_data = call("get_evidence", derived_read);
        assert(derived_data["basis"]["field_lineage"].Size() == derived_data["fields"].Size());
        assert(derived_data["basis"]["calculation"]["input_basis"] == association_data["basis"]);
        assert(!derived_data["basis"].HasMember("source"));
    }
    assert(Get(call("get_evidence", read, 200, "alice", true), "evidence_id") == Get(saved, "evidence_id"));
    call("get_evidence", read, 404, "bob");
    call("save_evidence", save_args, 404, "bob");
    call("save_evidence", save_args, 422, "viewer");
    auto forged = Parse(Canonical(save_args));
    forged.AddMember("rows", Value(rapidjson::kArrayType), forged.GetAllocator());
    call("save_evidence", forged, 400);
    for (const auto* fault : {"digest", "partial", "type"}) {
        querier.gateway.fault = fault;
        auto bad = Parse(Canonical(save_args));
        Set(bad, "request_id", std::string("fault-") + fault, bad.GetAllocator());
        assert(Get(call("save_evidence", bad, 502)["error"], "code") == "RESULT_INTEGRITY");
        assert(querier.gateway.calls.back() == "release_result_lease");
        auto lookup = Parse("{}");
        Set(lookup, "request_id", std::string("fault-") + fault, lookup.GetAllocator());
        call("get_artifact_operation", lookup, 404);
    }
    querier.gateway.fault.clear();
    auto report_args = Parse(
        R"({"request_id":"save-report","expected_revision":0,"report":{"title":"通用历史报告","context":{"revision":"ctx","purpose":"check","observation":"historical"},"evidence_ids":[],"blocks":[{"block_id":"table","kind":"table","evidence_id":"","mapping":{},"fields":["f0","f1"]}],"findings":[],"author":{"kind":"program"}}})");
    auto& r = report_args["report"];
    r["evidence_ids"].PushBack(Value(Get(saved, "evidence_id").c_str(), report_args.GetAllocator()),
                               report_args.GetAllocator());
    Set(r["blocks"][0], "evidence_id", Get(saved, "evidence_id"), report_args.GetAllocator());
    r["evidence_ids"].PushBack(Value(Get(association_saved, "evidence_id").c_str(), report_args.GetAllocator()),
                               report_args.GetAllocator());
    auto association_block = Parse(R"({"block_id":"correlation","kind":"table","mapping":{},"fields":["f0","f1"]})");
    Set(association_block, "evidence_id", Get(association_saved, "evidence_id"), association_block.GetAllocator());
    r["blocks"].PushBack(Copy(association_block, report_args.GetAllocator()), report_args.GetAllocator());
    auto chart =
        Parse(R"({"block_id":"bar","kind":"bar","title":"历史图形","evidence_id":"","mapping":{"x":"f0","y":"f1"}})");
    Set(chart, "evidence_id", Get(saved, "evidence_id"), chart.GetAllocator());
    r["blocks"].PushBack(Copy(chart, report_args.GetAllocator()), report_args.GetAllocator());
    auto report = call("save_report", report_args);
    auto image_args = Parse(R"({"report_id":"","revision":1,"block_id":"bar"})");
    Set(image_args, "report_id", Get(report, "report_id"), image_args.GetAllocator());
    const auto image = call("get_artifact_image", image_args);
    assert(Get(image, "svg").find("12.5") != std::string::npos && Get(image, "svg").find("<svg") != std::string::npos);
    assert(Get(image, "content_sha256") == Hash(Get(image, "svg")));
    call("get_artifact_image", image_args, 404, "bob");
    assert(client.Get("/artifacts/")->status == 200);
    assert(client.Get("/artifacts/render.mjs")->status == 404);
    auto select_args =
        Parse(R"({"request_id":"selection-http","report_id":"","report_revision":1,"block_id":"table","rows":[0]})");
    Set(select_args, "report_id", Get(report, "report_id"), select_args.GetAllocator());
    Set(select_args, "block_id", Get(report_args["report"]["blocks"][0], "block_id"), select_args.GetAllocator());
    auto selection_saved = call("save_selection", select_args);
    assert(Canonical(call("save_selection", select_args)) == Canonical(selection_saved));
    auto selection_read = Parse("{}");
    Set(selection_read, "selection_id", Get(selection_saved, "selection_id"), selection_read.GetAllocator());
    const auto original_selection = Canonical(call("get_selection", selection_read));
    auto associated_select = Parse(Canonical(select_args));
    Set(associated_select, "request_id", "associated-selection", associated_select.GetAllocator());
    Set(associated_select, "block_id", "correlation", associated_select.GetAllocator());
    const auto selected_association = call("save_selection", associated_select);
    auto associated_selection_read = Parse("{}");
    Set(associated_selection_read, "selection_id", Get(selected_association, "selection_id"),
        associated_selection_read.GetAllocator());
    const auto associated_selection = call("get_selection", associated_selection_read);
    assert(associated_selection["field_lineage"] == association_data["basis"]["field_lineage"]);
    assert(Get(call("get_selection", selection_read, 404, "bob")["error"], "code") == "NOT_FOUND");
    assert(Get(call("save_selection", select_args, 422, "viewer")["error"], "code") == "UNSUPPORTED_OPERATION");
    bool write_denied = false;
    try {
        artifacts.Invoke("viewer", "save_selection", select_args);
    } catch (const AccessError& e) {
        write_denied = e.code == "FORBIDDEN";
    }
    assert(write_denied);
    auto forged_selection = Parse(Canonical(select_args));
    forged_selection.AddMember("values", Value(rapidjson::kArrayType), forged_selection.GetAllocator());
    assert(Get(call("save_selection", forged_selection, 400)["error"], "code") == "INVALID_REQUEST");
    auto direct =
        Parse(R"({"request_id":"direct-evidence-selection","evidence_id":"","rows":[0],"fields":["f0","f1"]})");
    Set(direct, "evidence_id", Get(association_saved, "evidence_id"), direct.GetAllocator());
    const auto direct_receipt = call("save_selection", direct);
    assert(Canonical(call("save_selection", direct)) == Canonical(direct_receipt));
    auto direct_read = Parse("{}");
    Set(direct_read, "selection_id", Get(direct_receipt, "selection_id"), direct_read.GetAllocator());
    const auto direct_selected = call("get_selection", direct_read);
    assert(direct_selected["field_lineage"] == associated_selection["field_lineage"]);
    assert(direct_selected["values"] == associated_selection["values"]);
    assert(!direct_selected.HasMember("report_id") && !direct_selected.HasMember("context_revision"));
    call("save_selection", direct, 404, "bob");
    auto forged_direct = Parse(Canonical(direct));
    forged_direct.AddMember("values", Value(rapidjson::kArrayType), forged_direct.GetAllocator());
    call("save_selection", forged_direct, 400);
    auto mixed_selection = Parse(Canonical(direct));
    Set(mixed_selection, "report_id", Get(report, "report_id"), mixed_selection.GetAllocator());
    call("save_selection", mixed_selection, 400);
    auto get_report = Parse("{}");
    Set(get_report, "report_id", Get(report, "report_id"), get_report.GetAllocator());
    const auto original_report = Canonical(call("get_report", get_report));
    // Mutate and remove the actual source, then restart both services.
    channel = querier.database.AcquireChannel("sqlite", "fixture");
    assert(channel->ExecuteSql("UPDATE measurements SET value=999") >= 0);
    assert(channel->ExecuteSql("DROP TABLE measurements") >= 0);
    channel.reset();
    access_plugin.Stop();
    artifacts.Stop();
    // F1's real ledger publishes a short-lived execution manifest fixture.
    std::string manifest_result, exact_result, incomplete_association;
    {
        access::AccessStore store(access_state);
        bool created;
        auto invalid = Parse("{}");
        for (const char* key : {"fields", "rows", "basis"})
            invalid.AddMember(Value(key, invalid.GetAllocator()), Copy(association_data[key], invalid.GetAllocator()),
                              invalid.GetAllocator());
        invalid["basis"]["correlation"]["inputs"][0]["basis"]["complete"].SetBool(false);
        const auto invalid_op =
            store.Register("alice", "invalid-associated", "invalid-associated-digest", "correlation", &created);
        incomplete_association =
            Get(store.Complete("alice", Get(invalid_op, "operation_id"), invalid, 3600000), "result_ref");
        auto op = store.Register("alice", "manifest-fixture", "manifest-digest", "analysis", &created);
        auto manifest = Parse(
            R"({"fields":[],"rows":[],"basis":{"scope":"analysis_manifest","runtime_task_id":"fixture","derived_sources":[]}})");
        Value output(rapidjson::kObjectType);
        output.AddMember("source_ref", Copy(data["basis"]["source"]["source_ref"], manifest.GetAllocator()),
                         manifest.GetAllocator());
        manifest["basis"]["derived_sources"].PushBack(output, manifest.GetAllocator());
        manifest_result = Get(store.Complete("alice", Get(op, "operation_id"), manifest, 60000), "result_ref");
        auto exact_op = store.Register("alice", "exact-fixture", "exact-digest", "query", &created);
        auto exact = Parse(
            R"json({"fields":[{"field_id":"integer","native_type":"int64","logical_type":"number","nullable":false},{"field_id":"decimal","native_type":"decimal128(38,19)","logical_type":"number","nullable":false},{"field_id":"bytes","native_type":"binary","logical_type":"unknown","nullable":false},{"field_id":"time","native_type":"timestamp[ns,UTC]","logical_type":"temporal","nullable":false}],"rows":[[{"type":"int64","value":"9223372036854775807"},{"type":"decimal","value":"123.0000000000000000001"},{"type":"binary_hex","value":"00ff"},{"type":"string","value":"2026-11-29T06:00:00.123456789Z"}]],"basis":{"scope":"complete","source":{"description":{"meaning":"exact fixture"}}}})json");
        auto exact_source = Parse(R"({"source_id":"fixture:exact","source_revision":"exact"})");
        exact["basis"]["source"].AddMember("source_ref", Copy(exact_source, exact.GetAllocator()),
                                           exact.GetAllocator());
        exact_result = Get(store.Complete("alice", Get(exact_op, "operation_id"), exact, 60000), "result_ref");
    }
    assert(artifacts.Start() == 0 && access_plugin.Start() == 0);
    assert(Canonical(call("get_report", get_report)) == original_report);
    assert(Canonical(call("get_selection", selection_read)) == original_selection);
    assert(Get(call("get_artifact_image", image_args), "evidence_sha256") == Get(image, "evidence_sha256"));
    assert(Get(call("get_evidence", read)["rows"][0][1], "value") == "12.5");
    auto invalid_save = Parse(R"({"request_id":"reject-incomplete-association"})");
    Set(invalid_save, "result_ref", incomplete_association, invalid_save.GetAllocator());
    assert(Get(call("save_evidence", invalid_save, 502)["error"], "code") == "RESULT_INTEGRITY");
    auto exact_args = Parse(R"({"request_id":"save-exact"})");
    Set(exact_args, "result_ref", exact_result, exact_args.GetAllocator());
    auto exact_saved = call("save_evidence", exact_args);
    auto exact_read = Parse("{}");
    Set(exact_read, "evidence_id", Get(exact_saved, "evidence_id"), exact_read.GetAllocator());
    auto exact = call("get_evidence", exact_read);
    assert(Get(exact["rows"][0][0], "value") == "9223372036854775807");
    assert(Get(exact["rows"][0][1], "value") == "123.0000000000000000001");
    assert(Get(exact["rows"][0][2], "value") == "00ff");
    assert(Get(exact["rows"][0][3], "value") == "2026-11-29T06:00:00.123456789Z");
    auto manifest_args = Parse("{}");
    Set(manifest_args, "request_id", "save-manifest", manifest_args.GetAllocator());
    Set(manifest_args, "result_ref", manifest_result, manifest_args.GetAllocator());
    auto manifest_saved = call("save_evidence", manifest_args);
    auto get_manifest = Parse("{}");
    Set(get_manifest, "evidence_id", Get(manifest_saved, "evidence_id"), get_manifest.GetAllocator());
    assert(Get(call("get_evidence", get_manifest), "evidence_kind") == "analysis_manifest");
    auto linked = Parse(Canonical(save_args));
    Set(linked, "request_id", "linked", linked.GetAllocator());
    Value links(rapidjson::kArrayType);
    links.PushBack(Value(Get(manifest_saved, "evidence_id").c_str(), linked.GetAllocator()), linked.GetAllocator());
    linked.AddMember("input_evidence_ids", links, linked.GetAllocator());
    auto linked_saved = call("save_evidence", linked);
    auto linked_association = Parse(Canonical(linked));
    Set(linked_association, "request_id", "linked-associated", linked_association.GetAllocator());
    Set(linked_association, "result_ref", Get(association, "result_ref"), linked_association.GetAllocator());
    call("save_evidence", linked_association);
    auto wrong_link = Parse(Canonical(linked));
    Set(wrong_link, "request_id", "wrong-link", wrong_link.GetAllocator());
    Set(wrong_link, "result_ref", exact_result, wrong_link.GetAllocator());
    assert(Get(call("save_evidence", wrong_link, 400)["error"], "code") == "LINEAGE_MISMATCH");
    auto linked_read = Parse("{}");
    Set(linked_read, "evidence_id", Get(linked_saved, "evidence_id"), linked_read.GetAllocator());
    assert(Text(call("get_evidence", linked_read)["input_evidence_ids"][0]) == Get(manifest_saved, "evidence_id"));
    access_plugin.Stop();
    artifacts.Stop();
    // Expire only the private fixture's temporary F1 results. Durable receipts
    // must be consulted before any later attempt to reacquire the original result.
    sqlite3* expire = nullptr;
    assert(sqlite3_open(access_state.c_str(), &expire) == SQLITE_OK);
    assert(sqlite3_exec(expire, "UPDATE results SET expires=0", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(expire);
    querier.database.Stop();
    assert(artifacts.Start() == 0 && access_plugin.Start() == 0);
    querier.gateway.calls.clear();
    assert(Canonical(call("save_evidence", save_args)) == Canonical(saved));
    assert(querier.gateway.calls.empty());
    auto expired = Parse(Canonical(save_args));
    Set(expired, "request_id", "too-late", expired.GetAllocator());
    assert(Get(call("save_evidence", expired, 410)["error"], "code") == "RESULT_EXPIRED");
    auto different = Parse(Canonical(save_args));
    Set(different, "result_ref", "different", different.GetAllocator());
    call("save_evidence", different, 409);
    assert(Canonical(call("get_report", get_report)) == original_report);
    assert(Canonical(call("get_selection", selection_read)) == original_selection);
    assert(Canonical(call("get_evidence", association_read)) == original_association);
    assert(call("get_selection", associated_selection_read) == associated_selection);
    querier.gateway.calls.clear();
    assert(call("save_evidence", association_save) == association_saved);
    assert(querier.gateway.calls.empty());
    assert(Get(call("get_artifact_image", image_args), "evidence_sha256") == Get(image, "evidence_sha256"));
    access_plugin.Stop();
    artifacts.Stop();
    std::puts(
        "[PASS] real F1 copy, frozen meanings, integrity/type/partial faults, origins, permissions, expiry and "
        "source-independent restart");
}
