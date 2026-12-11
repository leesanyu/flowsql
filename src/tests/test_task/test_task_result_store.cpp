// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <framework/interfaces/iaccess_tools.h>
#include <services/scheduler/task_result_store.h>
#include <unistd.h>
#include <cassert>
#include <common/task_result_contract.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

using namespace flowsql;
using namespace flowsql::dataset;
using namespace flowsql::scheduler;

int main() {
    char directory[] = "/tmp/flowsql_task_result_XXXXXX";
    assert(mkdtemp(directory));
    TaskResultStorageOptions options;
    options.directory = directory;
    int64_t now = 100000;
    options.clock = [&] { return now; };
    options.retention_ms = 1000;
    arrow::Int64Builder numbers;
    arrow::StringBuilder groups;
    assert(numbers.AppendValues({9007199254740993LL, 2, 3}).ok());
    assert(groups.AppendValues({"A", "B", "A"}).ok());
    const auto x = numbers.Finish().ValueOrDie(), g = groups.Finish().ValueOrDie();
    TaskResultPublish request;
    request.execution_id = "execution_a";
    request.producer = "test.analysis";
    request.primary = arrow::Table::Make(
        arrow::schema({arrow::field("same", arrow::int64()), arrow::field("same", arrow::utf8())}), {x, g});
    request.analysis.auxiliary = {{"groups", request.primary->Slice(0, 2)}, {"empty", request.primary->Slice(0, 0)}};
    request.analysis.basis_json = R"({"scope":"complete","parameters":{"k":2},"description":"测试依据"})";
    request.analysis.views_json =
        R"([{"view_id":"groups","kind":"table","dataset_id":"groups","mapping":{},"selection":{"dataset_id":"primary","source_field":"f1","target_field":"f1"}}])";
    std::string encoded, error, result, lease;
    auto query = [&](TaskResultStore& store, const std::string& operation, const std::string& tail = "",
                     int expected = 0) {
        std::string response;
        const auto rc = store.Query(operation,
                                    "{\"execution_id\":\"execution_a\"" +
                                        (result.empty() ? "" : ",\"result_id\":\"" + result + "\"") + tail + "}",
                                    &response);
        if (rc != expected) std::cerr << operation << " " << rc << " " << response << '\n';
        assert(rc == expected);
        return task_results::Parse(response);
    };
    {
        TaskResultStore store(options);
        assert(store.Publish(request, &encoded, &error) == 0);
        const auto manifest = task_results::Parse(encoded);
        result = Get(manifest, "result_id");
        assert(manifest["datasets"].Size() == 3);
        assert(manifest["created_at_ms"].GetInt64() == now);
        const auto repeated = encoded;
        assert(store.Publish(request, &encoded, &error) == 0 && encoded == repeated);
        auto conflict = request;
        conflict.analysis.basis_json = "{}";
        assert(store.Publish(conflict, &encoded, &error) != 0 && error.find("different content") != std::string::npos);
        const auto page = query(store, "read", R"(,"dataset_id":"primary","limit":2)");
        assert(page["total_rows"].GetUint64() == 3 && page["rows"].Size() == 2 && page["has_more"].GetBool());
        assert(Get(page["rows"][0][0], "value") == "9007199254740993");
        assert(Get(page["fields"][0], "field_id") != Get(page["fields"][1], "field_id"));
        assert(Get(page["fields"][0], "name") == Get(page["fields"][1], "name"));
        const auto last = query(store, "read", R"(,"dataset_id":"primary","offset":2)");
        assert(last["rows"].Size() == 1 && !last["has_more"].GetBool());
        assert(query(store, "read", R"(,"dataset_id":"empty")")["fields"].Size() == 2);
        const auto selected = query(store, "select", R"(,"dataset_id":"primary","view_id":"groups","row_indices":[0])");
        assert(selected["total_rows"].GetUint64() == 2 && selected["row_indices"][1].GetInt64() == 2);
        const auto range = query(
            store, "select",
            R"(,"dataset_id":"primary","conditions":[{"field_id":"f0","op":"gte","value":{"type":"int64","value":"9007199254740993"}}])");
        assert(range["total_rows"].GetUint64() == 1);
        query(store, "read", R"(,"dataset_id":"primary","limit":1001)", 400);
        query(store, "read", R"(,"dataset_id":"../index")", 400);
        query(store, "select", R"(,"dataset_id":"primary","row_indices":[99])", 400);
        query(store, "select", R"(,"dataset_id":"primary","conditions":[{"field_id":"f0","op":"SQL","value":0}])", 400);
        std::string response;
        assert(store.Query("describe", "{\"execution_id\":\"execution_b\",\"result_id\":\"" + result + "\"}",
                           &response) == 404);
        const auto acquired = query(store, "lease", R"(,"action":"acquire","ttl_ms":5000)");
        lease = Get(acquired, "lease_id");
        std::thread first([&] {
            std::string out;
            assert(store.Query("describe", "{\"execution_id\":\"execution_a\",\"result_id\":\"" + result + "\"}",
                               &out) == 0);
        });
        std::thread second([&] {
            std::string out;
            assert(store.Query(
                       "read",
                       "{\"execution_id\":\"execution_a\",\"result_id\":\"" + result + "\",\"dataset_id\":\"primary\"}",
                       &out) == 0);
        });
        first.join();
        second.join();
        bool busy = false;
        try {
            TaskResultStore concurrent(options);
        } catch (const AccessError&) {
            busy = true;
        }
        assert(busy);
    }
    {
        // Reload uses the saved tables and declarations, independent of all source objects.
        std::ofstream(std::string(directory) + "/interrupted.pending") << "partial";
        std::ofstream(std::string(directory) + "/orphan_primary.arrow") << "uncommitted";
        TaskResultStore store(options);
        assert(!std::filesystem::exists(std::string(directory) + "/interrupted.pending"));
        assert(!std::filesystem::exists(std::string(directory) + "/orphan_primary.arrow"));
        assert(query(store, "read", R"(,"dataset_id":"primary")")["rows"].Size() == 3);
        now += 1500;
        assert(Get(query(store, "describe"), "state") == "expired");
        query(store, "read", R"(,"dataset_id":"primary")", 410);
        query(store, "lease", R"(,"action":"acquire")", 410);
        assert(query(store, "read", ",\"dataset_id\":\"primary\",\"lease_id\":\"" + lease + "\"")["rows"].Size() == 3);
        query(store, "lease", ",\"action\":\"release\",\"lease_id\":\"" + lease + "\"");
        assert(!std::filesystem::exists(std::string(directory) + "/" + result + "_primary.arrow"));
        query(store, "read", ",\"dataset_id\":\"primary\",\"lease_id\":\"" + lease + "\"", 410);
    }
    {
        options.total_bytes = 1;
        TaskResultStore store(options);
        auto next = request;
        next.execution_id = "next";
        assert(store.Publish(next, &encoded, &error) != 0);
        std::string out;
        assert(store.Query("list", R"({"execution_id":"next"})", &out) == 0);
        assert(task_results::Parse(out)["results"].Empty());
    }
    {
        options.total_bytes = 1024 * 1024;
        TaskResultStore store(options);
        request.stage_index = 1;
        assert(store.Publish(request, &encoded, &error) == 0);
        result = Get(task_results::Parse(encoded), "result_id");
        std::ofstream(std::string(directory) + "/" + result + "_primary.arrow", std::ios::binary) << "corrupt";
        query(store, "read", R"(,"dataset_id":"primary")", 503);
        std::string out;
        assert(store.Query("retire", R"({"execution_id":"execution_a"})", &out) == 0);
        assert(!std::filesystem::exists(std::string(directory) + "/" + result + "_primary.arrow"));
    }
    std::filesystem::remove_all(directory);
    std::cout << "task result store: all assertions passed\n";
}
