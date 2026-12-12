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

void CheckCompositeAndPathSelections() {
    char directory[] = "/tmp/flowsql_result_members_XXXXXX";
    assert(mkdtemp(directory));
    TaskResultStorageOptions options;
    options.directory = directory;
    TaskResultStore store(options);
    arrow::UInt64Builder row_ids, member_rows, counts;
    arrow::StringBuilder groups, partitions, member_partitions, labels;
    arrow::Int64Builder categories;
    arrow::Int32Builder nodes, parents, member_nodes;
    for (int64_t i = 0; i < 5001; ++i) {
        assert(row_ids.Append(i * 2).ok());
        assert(groups.Append(i % 2 ? "B" : "A").ok());
        assert(categories.Append(i % 3).ok());
        assert(partitions.Append(i % 5 ? "train" : "validation").ok());
        for (const auto node : {0, i % 2 ? 2 : 1}) {
            assert(member_nodes.Append(node).ok());
            assert(member_rows.Append(i * 2).ok());
            assert(member_partitions.Append(i % 5 ? "train" : "validation").ok());
        }
    }
    assert(nodes.AppendValues({0, 1, 2}).ok());
    assert(parents.AppendNull().ok() && parents.AppendValues({0, 0}).ok());
    assert(labels.AppendValues({"root", "A", "B"}).ok());
    assert(counts.AppendValues({4000, 2000, 2000}).ok());
    auto primary = arrow::Table::Make(
        arrow::schema({arrow::field("row_id", arrow::uint64()), arrow::field("group", arrow::utf8()),
                       arrow::field("category", arrow::int64()), arrow::field("partition", arrow::utf8())}),
        {row_ids.Finish().ValueOrDie(), groups.Finish().ValueOrDie(), categories.Finish().ValueOrDie(),
         partitions.Finish().ValueOrDie()});
    auto tree = arrow::Table::Make(
        arrow::schema({arrow::field("node", arrow::int32()), arrow::field("parent", arrow::int32()),
                       arrow::field("label", arrow::utf8()), arrow::field("count", arrow::uint64())}),
        {nodes.Finish().ValueOrDie(), parents.Finish().ValueOrDie(), labels.Finish().ValueOrDie(),
         counts.Finish().ValueOrDie()});
    auto members =
        arrow::Table::Make(arrow::schema({arrow::field("node", arrow::int32()), arrow::field("row_id", arrow::uint64()),
                                          arrow::field("partition", arrow::utf8())}),
                           {member_nodes.Finish().ValueOrDie(), member_rows.Finish().ValueOrDie(),
                            member_partitions.Finish().ValueOrDie()});
    TaskResultPublish request;
    request.execution_id = "members_execution";
    request.primary = primary;
    request.analysis.auxiliary = {{"cells", primary->Slice(0, 6)}, {"nodes", tree}, {"members", members}};
    request.analysis.views_json = R"([
      {"view_id":"cells","kind":"heatmap","dataset_id":"cells","mapping":{"x":"f1","y":"f2","value":"f0"},
       "selection":{"dataset_id":"primary","source_field":"f1","target_field":"f1",
          "additional_matches":[{"source_field":"f2","target_field":"f2"}]}},
      {"view_id":"tree","kind":"tree","dataset_id":"nodes","mapping":{"node":"f0","parent":"f1","label":"f2","count":"f3"},
       "selection":{"dataset_id":"members","source_field":"f0","target_field":"f0",
          "lookup":{"dataset_id":"primary","source_field":"f1","target_field":"f0"}}}
    ])";
    std::string encoded, error;
    assert(store.Publish(request, &encoded, &error) == 0);
    const auto manifest = task_results::Parse(encoded);
    const auto query = [&](const std::string& tail) {
        std::string output;
        const auto rc = store.Query("select",
                                    "{\"execution_id\":\"members_execution\",\"result_id\":\"" +
                                        Get(manifest, "result_id") + "\"," + tail + "}",
                                    &output);
        if (rc) std::cerr << rc << ' ' << output << '\n';
        assert(rc == 0);
        return task_results::Parse(output);
    };
    const auto cell = query(R"("dataset_id":"primary","view_id":"cells","row_indices":[0],"limit":1000)");
    assert(cell["total_rows"].GetUint64() == 834 && cell["rows"].Size() == 834);
    assert(cell["row_indices"][1].GetInt64() == 6 && Get(cell["rows"][1][0], "value") == "12");
    const auto filtered = query(
        R"("dataset_id":"primary","view_id":"cells","row_indices":[0],"conditions":[{"field_id":"f3","op":"eq","value":{"type":"string","value":"validation"}}])");
    assert(filtered["total_rows"].GetUint64() == 167);
    const auto root = query(R"("dataset_id":"primary","view_id":"tree","row_indices":[0],"offset":5000)");
    assert(root["total_rows"].GetUint64() == 5001 && root["rows"].Size() == 1);
    assert(root["row_indices"][0].GetInt64() == 5000 && Get(root["rows"][0][0], "value") == "10000");
    const auto leaf = query(R"("dataset_id":"primary","view_id":"tree","row_indices":[1])");
    assert(leaf["total_rows"].GetUint64() == 2501 && leaf["row_indices"][1].GetInt64() == 2);
    const auto combined = query(R"("dataset_id":"primary","view_id":"tree","row_indices":[1,2])");
    assert(combined["total_rows"].GetUint64() == 5001);
    const auto path = query(R"("dataset_id":"members","view_id":"tree","row_indices":[0],"offset":5000)");
    assert(path["total_rows"].GetUint64() == 5001 && Get(path["rows"][0][1], "value") == "10000");
}

int main() {
    CheckCompositeAndPathSelections();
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
