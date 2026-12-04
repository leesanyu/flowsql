// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <framework/core/dataframe.h>
#include <framework/core/dataframe_channel.h>
#include <framework/interfaces/ichannel_registry.h>
#include <framework/interfaces/imetadata_description.h>
#include <services/data_access/data_access_plugin.h>
#include <unistd.h>
#include <cassert>
#include <common/loader.hpp>
#include <filesystem>
#include <fstream>

using namespace flowsql;
using namespace flowsql::dataset;

int main() {
    char directory[] = "/tmp/flowsql-access-relations-XXXXXX";
    assert(mkdtemp(directory));
    const std::string root = directory;
    std::filesystem::create_directories(root + "/frames");
    auto* loader = PluginLoader::Single();
    struct Libraries {
        PluginLoader* loader;
        ~Libraries() {
            loader->StopAll();
            assert(loader->Unload() == 0);
        }
    } libraries{loader};
    const char* names[]{"libflowsql_config_channel.so", "libflowsql_builtin.so", "libflowsql_catalog.so"};
    const std::string config = "db_path=" + root + "/config.db";
    const std::string catalog = "data_dir=" + root + "/frames;operator_db_path=" + root + "/catalog.db";
    const char* options[]{config.c_str(), "", catalog.c_str()};
    assert(loader->Load(get_absolute_process_path(), names, options, 3) == 0 && loader->StartAll() == 0);
    auto* registry = static_cast<IChannelRegistry*>(loader->First(IID_CHANNEL_REGISTRY));
    auto* descriptions = static_cast<IMetadataDescription*>(loader->First(IID_METADATA_DESCRIPTION));
    assert(registry && descriptions);
    auto frame = [&](const char* name, const std::vector<std::string>& fields) {
        auto channel = std::make_shared<DataFrameChannel>("dataframe", name);
        assert(channel->Open() == 0);
        arrow::FieldVector schema;
        arrow::ArrayVector arrays;
        for (const auto& field : fields) {
            schema.push_back(arrow::field(field, arrow::int64()));
            arrow::Int64Builder values;
            assert(values.Append(1).ok());
            arrays.push_back(values.Finish().ValueOrDie());
        }
        DataFrame data;
        data.FromArrow(arrow::RecordBatch::Make(arrow::schema(schema), 1, arrays));
        assert(channel->Write(&data) == 0 && registry->Register(name, channel) == 0);
    };
    frame("orders", {"tenant", "customer_key", "amount"});
    frame("customers", {"customer_no", "tenant_no"});
    frame("private_directory", {"private_join_key"});
    const auto locator = [](const char* name) {
        auto out = access::Parse(R"({"kind":"dataframe"})");
        Set(out, "name", name, out.GetAllocator());
        return out;
    };
    const auto describe = [&](const char* name) {
        auto request = access::Parse(R"({"target":{"kind":"channel"}})");
        Set(request["target"], "locator", Copy(locator(name), request.GetAllocator()), request.GetAllocator());
        std::string response;
        assert(descriptions->Describe(Encode(request).c_str(), &response) == 0);
        return access::Parse(response);
    };
    const auto save = [&](const char* name, const Value& changes) {
        auto request = access::Parse("{}");
        auto& a = request.GetAllocator();
        Set(request, "locator", Copy(locator(name), a), a);
        Set(request, "basis", Copy(describe(name)["data"]["basis"], a), a);
        Set(request, "editor_changes", Copy(changes, a), a);
        std::string response;
        const int rc = descriptions->SaveChannel(Encode(request).c_str(), &response);
        if (rc) std::fprintf(stderr, "%s\n", response.c_str());
        assert(rc == 0);
        return access::Parse(response);
    };
    save("customers", access::Parse(R"({"description":"Customers scoped by tenant"})"));
    save("private_directory", access::Parse(R"({"description":"Unrelated private data"})"));
    const auto target = describe("customers");
    const auto hidden = describe("private_directory");
    const auto dictionary_id = [](const Value& described, const char* name) {
        for (const auto& f : described["data"]["description"]["document"]["fields"].GetArray())
            if (Get(f, "name") == name) return Get(f, "field_id");
        assert(false);
        return std::string{};
    };
    auto edits = access::Parse(R"({"description":"Tenant-scoped orders","relations":[]})");
    auto& ea = edits.GetAllocator();
    auto relation = access::Parse(R"({"field_map":{}})");
    Set(relation, "dictionary_ref", Get(target["data"]["basis"], "dictionary_ref"), relation.GetAllocator());
    Set(relation["field_map"], "tenant", dictionary_id(target, "tenant_no"), relation.GetAllocator());
    Set(relation["field_map"], "customer_key", dictionary_id(target, "customer_no"), relation.GetAllocator());
    edits["relations"].PushBack(Copy(relation, ea), ea);
    relation = access::Parse(R"({"field_map":{}})");
    Set(relation, "dictionary_ref", Get(hidden["data"]["basis"], "dictionary_ref"), relation.GetAllocator());
    Set(relation["field_map"], "customer_key", dictionary_id(hidden, "private_join_key"), relation.GetAllocator());
    edits["relations"].PushBack(Copy(relation, ea), ea);
    save("orders", edits);

    assert(setenv("FLOWSQL_ACCESS_RELATIONS_ALICE", "relations-alice-isolated-test-token-000", 1) == 0);
    assert(setenv("FLOWSQL_ACCESS_RELATIONS_BOB", "relations-bob-isolated-test-token-00000", 1) == 0);
    std::ofstream(root + "/policy.json")
        << R"({"subjects":[{"principal":"alice","token_env":"FLOWSQL_ACCESS_RELATIONS_ALICE","sources":[
        {"locator":{"kind":"dataframe","name":"orders"},"operations":["query"]},
        {"locator":{"kind":"dataframe","name":"customers"},"operations":["query"]}]},
        {"principal":"bob","token_env":"FLOWSQL_ACCESS_RELATIONS_BOB","sources":[
        {"locator":{"kind":"dataframe","name":"orders"},"operations":["query"]}]}]})";
    httplib::Server reservation;
    const int port = reservation.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread listen([&] { reservation.listen_after_bind(); });
    reservation.wait_until_ready();
    reservation.stop();
    listen.join();
    auto settings = access::Parse("{}");
    auto& sa = settings.GetAllocator();
    settings.AddMember("port", port, sa);
    Set(settings, "state_path", root + "/state.db", sa);
    Set(settings, "policy_file", root + "/policy.json", sa);
    Set(settings, "contract_file", std::string(FLOWSQL_SOURCE_DIR) + "/../config/agent-data-access/api.schema.json",
        sa);
    access::DataAccessPlugin plugin;
    assert(plugin.Option(Encode(settings).c_str()) == 0 && plugin.Load(loader) == 0 && plugin.Start() == 0);
    httplib::Client client("127.0.0.1", port);
    const auto call = [&](const char* token, const char* tool, const Value& args) {
        auto body = access::Parse("{}");
        Set(body, "name", tool, body.GetAllocator());
        Set(body, "arguments", Copy(args, body.GetAllocator()), body.GetAllocator());
        auto response = client.Post("/data-access/call", {{"Authorization", std::string("Bearer ") + token}},
                                    Encode(body), "application/json");
        assert(response);
        if (response->status != 200) std::fprintf(stderr, "%s\n", response->body.c_str());
        assert(response->status == 200);
        return access::Parse(response->body);
    };
    const char* alice = std::getenv("FLOWSQL_ACCESS_RELATIONS_ALICE");
    const char* bob = std::getenv("FLOWSQL_ACCESS_RELATIONS_BOB");
    auto listing = call(alice, "list_sources", access::Parse("{}"));
    assert(listing["sources"].Size() == 2);
    auto request = access::Parse("{}");
    Set(request, "source_ref", Copy(listing["sources"][0]["source_ref"], request.GetAllocator()),
        request.GetAllocator());
    auto described = call(alice, "describe_source", request);
    assert(described.HasMember("relations"));
    assert(Get(described, "relation_state") == "partial");
    assert(described["relations"].Size() == 1);
    const auto& link = described["relations"][0];
    assert(link["left"] == listing["sources"][0]["source_ref"]);
    assert(link["right"] == listing["sources"][1]["source_ref"]);
    assert(Get(link, "cardinality") == "unknown");
    assert(
        link["keys"] ==
        access::Parse(
            R"({"keys":[{"left_field_id":"f0","right_field_id":"f1"},{"left_field_id":"f1","right_field_id":"f0"}]})")
            ["keys"]);
    assert(link["description_refs"].Size() == 2 && link["constraints"].Size() == 2);
    assert(link["description_refs"][1]["basis"] == target["data"]["basis"]);
    const auto hidden_ref = Get(hidden["data"]["basis"], "dictionary_ref");
    for (const auto* value : {&listing, &described}) {
        assert(Encode(*value).find(hidden_ref) == std::string::npos);
        assert(Encode(*value).find(dictionary_id(hidden, "private_join_key")) == std::string::npos);
    }
    const auto restricted = call(bob, "describe_source", request);
    assert(restricted["relations"].Empty());
    assert(Encode(restricted).find(Get(target["data"]["basis"], "dictionary_ref")) == std::string::npos);
    auto other = access::Parse("{}");
    Set(other, "source_ref", Copy(listing["sources"][1]["source_ref"], other.GetAllocator()), other.GetAllocator());
    assert(Get(call(alice, "describe_source", other), "relation_state") == "unknown");
    // An updated dictionary does not silently retarget a relation to a different revision.
    save("customers", access::Parse(R"({"description":"Customers with revised meaning"})"));
    assert(call(alice, "describe_source", request)["relations"].Empty());
    plugin.Stop();
    std::puts("[PASS] real metadata relation mapping, compound keys, unknown semantics and authorized targets");
}
