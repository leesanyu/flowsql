// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <services/data_access/data_access_plugin.h>
#include <services/database/database_plugin.h>
#include <unistd.h>
#include <cassert>
#include <fstream>

using namespace flowsql;
using namespace flowsql::dataset;
using flowsql::access::Parse;
class Providers : public IQuerier, public IChannelDatasetDescriptor {
 public:
    database::DatabasePlugin database;
    std::atomic_bool blocked{false}, entered{false};
    const char* ProviderId() const override { return "database"; }
    int Describe(const ChannelDatasetRequest& request, ChannelDatasetSnapshot* output,
                 DataSemanticsError* error) override {
        if (blocked) {
            entered = true;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (blocked && std::chrono::steady_clock::now() < deadline) usleep(1000);
            assert(!blocked);
        }
        return database.Describe(request, output, error);
    }
    int Traverse(const Guid& iid, fntraverse visitor) override {
        if (auto* pointer = First(iid)) return visitor(pointer);
        return 0;
    }
    void* First(const Guid& iid) override {
        if (!std::memcmp(&iid, &IID_DATABASE_FACTORY, sizeof(Guid))) return static_cast<IDatabaseFactory*>(&database);
        if (!std::memcmp(&iid, &IID_DATABASE_CHANNEL_LEASE_PROVIDER, sizeof(Guid)))
            return static_cast<IDatabaseChannelLeaseProvider*>(&database);
        if (!std::memcmp(&iid, &IID_CHANNEL_DATASET_DESCRIPTOR, sizeof(Guid)))
            return static_cast<IChannelDatasetDescriptor*>(this);
        return nullptr;
    }
};
int main() {
    char temporary[] = "/tmp/flowsql-correlation-runtime-XXXXXX";
    assert(mkdtemp(temporary));
    const std::string root = temporary;
    Providers providers;
    assert(providers.database.Option(("type=sqlite;name=business;path=" + root + "/fixture.db").c_str()) == 0);
    assert(providers.database.Load(&providers) == 0 && providers.database.Start() == 0);
    {
        auto channel = providers.database.AcquireChannel("sqlite", "business");
        for (const char* sql :
             {"CREATE TABLE orders(tenant INTEGER, customer INTEGER, amount INTEGER)",
              "INSERT INTO orders VALUES(1,1,10),(1,1,20),(2,1,30),(1,NULL,40),(1,9007199254740993,50)",
              "CREATE TABLE customers(tenant INTEGER, customer INTEGER, region INTEGER)",
              "INSERT INTO customers VALUES(1,1,7),(1,1,8),(2,1,9),(1,9007199254740992,10)",
              "CREATE TABLE regions(region INTEGER, label TEXT)",
              "INSERT INTO regions VALUES(7,'east'),(8,'west'),(9,'south')"})
            assert(channel->ExecuteSql(sql) >= 0);
    }
    assert(setenv("FLOWSQL_CORRELATION_ALICE", "correlation-alice-fixture-only-token-0000", 1) == 0);
    assert(setenv("FLOWSQL_CORRELATION_BOB", "correlation-bob-fixture-only-token-000000", 1) == 0);
    auto policy = Parse(
        R"({"subjects":[{"principal":"alice","token_env":"FLOWSQL_CORRELATION_ALICE","sources":[]},{"principal":"bob","token_env":"FLOWSQL_CORRELATION_BOB","sources":[]}]})");
    for (const char* table : {"orders", "customers", "regions"}) {
        auto grant = Parse(
            R"({"locator":{"kind":"database_table","type":"sqlite","name":"business","schema":"main"},"operations":["query"]})");
        Set(grant["locator"], "table", table, grant.GetAllocator());
        policy["subjects"][0]["sources"].PushBack(Copy(grant, policy.GetAllocator()), policy.GetAllocator());
    }
    const auto save_policy = [&] { std::ofstream(root + "/policy.json") << Encode(policy); };
    save_policy();
    httplib::Server reservation;
    const int port = reservation.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread listen([&] { reservation.listen_after_bind(); });
    reservation.wait_until_ready();
    reservation.stop();
    listen.join();
    auto options = Parse("{}");
    auto& a = options.GetAllocator();
    options.AddMember("port", port, a);
    Set(options, "policy_file", root + "/policy.json", a);
    Set(options, "state_path", root + "/state.db", a);
    Set(options, "contract_file", std::string(FLOWSQL_SOURCE_DIR) + "/../config/agent-data-access/api.schema.json", a);
    access::DataAccessPlugin plugin;
    assert(plugin.Option(Encode(options).c_str()) == 0 && plugin.Load(&providers) == 0 && plugin.Start() == 0);
    httplib::Client client("127.0.0.1", port);
    const auto call = [&](const char* tool, const Value& args, int expected = 200, bool bob = false) {
        auto body = Parse("{}");
        Set(body, "name", tool, body.GetAllocator());
        Set(body, "arguments", Copy(args, body.GetAllocator()), body.GetAllocator());
        auto response = client.Post(
            "/data-access/call",
            {{"Authorization",
              std::string("Bearer ") + std::getenv(bob ? "FLOWSQL_CORRELATION_BOB" : "FLOWSQL_CORRELATION_ALICE")}},
            Encode(body), "application/json");
        assert(response);
        if (response->status != expected) std::fprintf(stderr, "%s\n", response->body.c_str());
        assert(response->status == expected);
        return Parse(response->body);
    };
    const auto wait = [&](const Value& submitted, bool bob = false) {
        auto request = Parse("{}");
        Set(request, "operation_id", Get(submitted, "operation_id"), request.GetAllocator());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            auto record = call("get_operation", request, 200, bob);
            const auto status = Get(record, "status");
            if (status != "queued" && status != "running" && status != "cancelling") return record;
            usleep(1000);
        }
        assert(false);
        return Parse("{}");
    };
    const auto read = [&](const Value& record) {
        assert(Get(record, "status") == "completed");
        auto request = Parse("{}");
        Set(request, "result_ref", Get(record, "result_ref"), request.GetAllocator());
        return call("read_result", request);
    };
    const auto listing = call("list_sources", Parse("{}"));
    const auto query = [&](size_t source, const char* request_id, int limit = -1) {
        auto args = Parse(R"({"workflow":[{"type":"view","query":[{"op":"raw","fields":["f0","f1"]}]}]})");
        Set(args, "request_id", request_id, args.GetAllocator());
        Set(args, "source_ref", Copy(listing["sources"][source]["source_ref"], args.GetAllocator()),
            args.GetAllocator());
        if (source != 2) args["workflow"][0]["query"][0]["fields"].PushBack("f2", args.GetAllocator());
        if (limit >= 0) args.AddMember("limit", limit, args.GetAllocator());
        return wait(call("query", args));
    };
    auto orders = query(0, "orders"), customers = query(1, "customers"), regions = query(2, "regions");
    assert(read(orders)["basis"].HasMember("complete"));
    assert(read(orders)["basis"]["complete"].GetBool());
    auto join = Parse(
        R"({"request_id":"associate","operation":"inner_join","keys":[{"left_field_id":"f0","right_field_id":"f0"},{"left_field_id":"f1","right_field_id":"f1"}],"projection":[{"side":"left","field_id":"f0","as":"tenant"},{"side":"left","field_id":"f1","as":"customer"},{"side":"left","field_id":"f2","as":"amount"},{"side":"right","field_id":"f2","as":"region"}]})");
    Set(join, "left_result_ref", Get(orders, "result_ref"), join.GetAllocator());
    Set(join, "right_result_ref", Get(customers, "result_ref"), join.GetAllocator());
    const auto submitted = call("correlate_results", join);
    assert(Get(submitted, "kind") == "correlation" && Get(submitted, "status") == "queued");
    const auto joined = wait(submitted);
    assert(Get(call("correlate_results", join), "operation_id") == Get(joined, "operation_id"));
    const auto result = read(joined);
    assert(result["rows"].Size() == 5);
    assert(result["basis"]["correlation"]["inputs"][0]["basis"]["source"]["source_ref"] ==
           listing["sources"][0]["source_ref"]);
    auto chain = Parse(
        R"({"request_id":"ownership","operation":"left_join","keys":[{"left_field_id":"f3","right_field_id":"f0"}],"projection":[{"side":"left","field_id":"f2","as":"amount"},{"side":"right","field_id":"f1","as":"region"}]})");
    Set(chain, "left_result_ref", Get(joined, "result_ref"), chain.GetAllocator());
    Set(chain, "right_result_ref", Get(regions, "result_ref"), chain.GetAllocator());
    const auto three = read(wait(call("correlate_results", chain)));
    assert(three["rows"].Size() == 5);
    assert(three["basis"]["correlation"]["inputs"][0]["source_refs"].Size() == 2);
    assert(three["basis"]["correlation"]["inputs"][1]["source_refs"][0] == listing["sources"][2]["source_ref"]);
    assert(three["basis"]["correlation"]["inputs"][0]["basis"] == result["basis"]);
    Set(join, "operation", "left_join", join.GetAllocator());
    call("correlate_results", join, 409);
    Set(join, "request_id", "foreign", join.GetAllocator());
    assert(Get(wait(call("correlate_results", join, 200, true), true), "error_code") == "NOT_FOUND");
    auto limited = query(0, "limited", 1);
    assert(!read(limited)["basis"]["complete"].GetBool());
    Set(join, "request_id", "incomplete", join.GetAllocator());
    Set(join, "left_result_ref", Get(limited, "result_ref"), join.GetAllocator());
    assert(Get(wait(call("correlate_results", join)), "error_code") == "CORRELATION_INCOMPLETE");
    Set(join, "request_id", "budget", join.GetAllocator());
    Set(join, "left_result_ref", Get(orders, "result_ref"), join.GetAllocator());
    join.AddMember("max_rows", 1, join.GetAllocator());
    assert(Get(wait(call("correlate_results", join)), "error_code") == "RESULT_LIMIT");
    join.RemoveMember("max_rows");
    // Hold a real metadata call at a deterministic boundary while cancelling.
    providers.blocked = true;
    Set(join, "request_id", "cancel", join.GetAllocator());
    const auto cancelling = call("correlate_results", join);
    const auto gate_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!providers.entered && std::chrono::steady_clock::now() < gate_deadline) usleep(1000);
    assert(providers.entered);
    auto cancel = Parse("{}");
    Set(cancel, "operation_id", Get(cancelling, "operation_id"), cancel.GetAllocator());
    assert(Get(call("cancel_operation", cancel), "status") == "cancelling");
    providers.blocked = false;
    assert(Get(wait(cancelling), "status") == "cancelled");
    assert(Get(call("correlate_results", join), "status") == "cancelled");
    plugin.Stop();
    policy["subjects"][0].AddMember("result_ttl_ms", 20, policy.GetAllocator());
    save_policy();
    assert(plugin.Option(Encode(options).c_str()) == 0 && plugin.Start() == 0);
    const auto expires = query(0, "expiring");
    usleep(40000);
    Set(join, "request_id", "expired-input", join.GetAllocator());
    Set(join, "left_result_ref", Get(expires, "result_ref"), join.GetAllocator());
    assert(Get(wait(call("correlate_results", join)), "error_code") == "RESULT_EXPIRED");
    // Changing the source grant invalidates use of an earlier result for a new operation.
    plugin.Stop();
    policy["subjects"][0].RemoveMember("result_ttl_ms");
    policy["subjects"][0]["sources"][0]["operations"].Clear();
    save_policy();
    assert(plugin.Option(Encode(options).c_str()) == 0 && plugin.Start() == 0);
    Set(join, "request_id", "revoked", join.GetAllocator());
    Set(join, "left_result_ref", Get(orders, "result_ref"), join.GetAllocator());
    assert(Get(wait(call("correlate_results", join)), "error_code") == "FORBIDDEN");
    plugin.Stop();
    providers.database.Stop();
    std::puts("[PASS] real three-source HTTP correlation, ownership, completeness, retry, budgets and revoked grants");
}
