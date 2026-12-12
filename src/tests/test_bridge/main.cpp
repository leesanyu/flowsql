// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <arrow/api.h>
#include <httplib.h>

#include "framework/core/dataframe.h"
#include "framework/core/dataframe_channel.h"
#include "framework/interfaces/ioperator_cancellation.h"
#include "framework/interfaces/ioperator_catalog.h"
#include "services/bridge/arrow_ipc_serializer.h"
#include "services/bridge/bridge_plugin.h"
#include "services/bridge/python_operator_bridge.h"

using namespace flowsql;
using namespace flowsql::bridge;

int test_bridge_cancellation() {
    httplib::Server server;
    std::atomic<bool> entered{false}, cancelled{false}, released{false}, finished{false};
    server.Post("/operators/python/invocations/prepare/fixture/slow", [](const auto&, auto& response) {
        response.set_content(
            R"({"invocation_token":"run","component_revision":"fixture-revision","effective_parameters":{},"inputs":[],"config_refs":[]})",
            "application/json");
    });
    server.Post("/operators/python/invocations/release",
                [](const auto&, auto& response) { response.set_content("{}", "application/json"); });
    server.Post("/operators/python/work/fixture/slow", [&](const auto&, auto& response) {
        entered = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!released && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        response.status = 500;
    });
    const auto port = server.bind_to_any_port("127.0.0.1");
    if (port <= 0) return -1;
    std::thread listener([&] { server.listen_after_bind(); });
    server.wait_until_ready();
    int result = -1;
    {
        flowsql::bridge::OperatorMeta metadata;
        metadata.category = "fixture";
        metadata.name = "slow";
        metadata.contract.component_revision = "fixture-revision";
        PythonOperatorBridge bridge(metadata, "127.0.0.1", port);
        IOperator* base = &bridge;
        auto* cancellation = dynamic_cast<IOperatorCancellation*>(base);
        if (cancellation) {
            cancellation->SetCancellationProbe([&] { return cancelled.load(); });
            DataFrameChannel input("fixture", "in"), output("fixture", "out");
            input.Open();
            output.Open();
            DataFrame frame;
            frame.SetSchema({{"x", DataType::INT32, 0, ""}});
            frame.AppendRow({int32_t(1)});
            input.Write(&frame);
            int work_result = 0;
            std::thread invocation([&] {
                work_result = bridge.Work(&input, &output);
                finished = true;
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!entered && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            const auto started = std::chrono::steady_clock::now();
            cancelled = true;
            while (!finished && std::chrono::steady_clock::now() - started < std::chrono::seconds(1))
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            const bool interrupted = entered && finished;
            released = true;
            invocation.join();
            cancellation->SetCancellationProbe({});
            result = interrupted && work_result != 0 ? 0 : -1;
        }
    }
    server.stop();
    listener.join();
    printf("%s: Bridge cancels a real pending HTTP request within one second\n", result ? "FAIL" : "PASS");
    return result;
}

// ============================================================
// 测试 1: Arrow IPC 序列化/反序列化
// ============================================================
int test_arrow_ipc_serializer() {
    printf("\n=== Test: Arrow IPC Serializer ===\n");

    // 构建测试 RecordBatch
    auto schema = arrow::schema({
        arrow::field("id", arrow::int32()),
        arrow::field("name", arrow::utf8()),
        arrow::field("value", arrow::float64()),
    });

    arrow::Int32Builder id_builder;
    arrow::StringBuilder name_builder;
    arrow::DoubleBuilder value_builder;

    id_builder.AppendValues({1, 2, 3});
    name_builder.AppendValues({"alpha", "beta", "gamma"});
    value_builder.AppendValues({1.1, 2.2, 3.3});

    std::shared_ptr<arrow::Array> id_arr, name_arr, value_arr;
    id_builder.Finish(&id_arr);
    name_builder.Finish(&name_arr);
    value_builder.Finish(&value_arr);

    auto batch = arrow::RecordBatch::Make(schema, 3, {id_arr, name_arr, value_arr});

    // 序列化
    std::string ipc_data;
    int ret = ArrowIpcSerializer::Serialize(batch, &ipc_data);
    if (ret != 0) {
        printf("FAIL: Serialize returned %d\n", ret);
        return -1;
    }
    printf("Serialized %d rows to %zu bytes\n", batch->num_rows(), ipc_data.size());

    // 反序列化
    std::shared_ptr<arrow::RecordBatch> restored;
    ret = ArrowIpcSerializer::Deserialize(ipc_data, &restored);
    if (ret != 0) {
        printf("FAIL: Deserialize returned %d\n", ret);
        return -1;
    }

    // 验证
    if (restored->num_rows() != 3) {
        printf("FAIL: expected 3 rows, got %lld\n", (long long)restored->num_rows());
        return -1;
    }
    if (restored->num_columns() != 3) {
        printf("FAIL: expected 3 columns, got %d\n", restored->num_columns());
        return -1;
    }
    if (!restored->Equals(*batch)) {
        printf("FAIL: restored batch != original batch\n");
        return -1;
    }

    printf("PASS: Arrow IPC round-trip OK (3 rows, %zu bytes)\n", ipc_data.size());
    return 0;
}

// ============================================================
// 测试 2: DataFrame → Arrow IPC → DataFrame 往返
// ============================================================
int test_dataframe_ipc_roundtrip() {
    printf("\n=== Test: DataFrame IPC Round-trip ===\n");

    // 创建源 DataFrame
    DataFrame src;
    src.SetSchema({
        {"id", DataType::INT32, 0, ""},
        {"protocol", DataType::STRING, 0, ""},
        {"bytes", DataType::INT64, 0, ""},
    });
    src.AppendRow({int32_t(1), std::string("HTTP"), int64_t(1024)});
    src.AppendRow({int32_t(2), std::string("DNS"), int64_t(64)});
    src.AppendRow({int32_t(3), std::string("TLS"), int64_t(2048)});

    // DataFrame → Arrow → IPC bytes
    auto batch = src.ToArrow();
    if (!batch) {
        printf("FAIL: ToArrow() returned null\n");
        return -1;
    }

    std::string ipc_data;
    if (ArrowIpcSerializer::Serialize(batch, &ipc_data) != 0) {
        printf("FAIL: Serialize failed\n");
        return -1;
    }

    // IPC bytes → Arrow → DataFrame
    std::shared_ptr<arrow::RecordBatch> restored_batch;
    if (ArrowIpcSerializer::Deserialize(ipc_data, &restored_batch) != 0) {
        printf("FAIL: Deserialize failed\n");
        return -1;
    }

    DataFrame dst;
    dst.FromArrow(restored_batch);

    // 验证
    if (dst.RowCount() != 3) {
        printf("FAIL: expected 3 rows, got %d\n", dst.RowCount());
        return -1;
    }

    auto row0 = dst.GetRow(0);
    if (std::get<int32_t>(row0[0]) != 1) {
        printf("FAIL: row0[0] != 1\n");
        return -1;
    }
    if (std::get<std::string>(row0[1]) != "HTTP") {
        printf("FAIL: row0[1] != HTTP\n");
        return -1;
    }
    if (std::get<int64_t>(row0[2]) != 1024) {
        printf("FAIL: row0[2] != 1024\n");
        return -1;
    }

    printf("PASS: DataFrame IPC round-trip OK (3 rows)\n");
    return 0;
}

// ============================================================
// 测试 3: 空 RecordBatch 序列化
// ============================================================
int test_empty_batch() {
    printf("\n=== Test: Empty RecordBatch ===\n");

    auto schema = arrow::schema({arrow::field("x", arrow::int32())});
    auto batch = arrow::RecordBatch::Make(schema, 0, {std::make_shared<arrow::Int32Array>(0, nullptr)});

    // 构建空数组
    arrow::Int32Builder builder;
    std::shared_ptr<arrow::Array> arr;
    builder.Finish(&arr);
    batch = arrow::RecordBatch::Make(schema, 0, {arr});

    std::string ipc_data;
    if (ArrowIpcSerializer::Serialize(batch, &ipc_data) != 0) {
        printf("FAIL: Serialize empty batch failed\n");
        return -1;
    }

    std::shared_ptr<arrow::RecordBatch> restored;
    if (ArrowIpcSerializer::Deserialize(ipc_data, &restored) != 0) {
        printf("FAIL: Deserialize empty batch failed\n");
        return -1;
    }

    if (restored->num_rows() != 0) {
        printf("FAIL: expected 0 rows, got %lld\n", (long long)restored->num_rows());
        return -1;
    }

    printf("PASS: Empty RecordBatch round-trip OK\n");
    return 0;
}

// ============================================================
// 测试 4: 错误处理
// ============================================================
int test_error_handling() {
    printf("\n=== Test: Error Handling ===\n");

    // null batch
    std::string out;
    if (ArrowIpcSerializer::Serialize(nullptr, &out) != -1) {
        printf("FAIL: Serialize(null) should return -1\n");
        return -1;
    }

    // null output
    auto schema = arrow::schema({arrow::field("x", arrow::int32())});
    arrow::Int32Builder builder;
    builder.Append(42);
    std::shared_ptr<arrow::Array> arr;
    builder.Finish(&arr);
    auto batch = arrow::RecordBatch::Make(schema, 1, {arr});
    if (ArrowIpcSerializer::Serialize(batch, nullptr) != -1) {
        printf("FAIL: Serialize(batch, null) should return -1\n");
        return -1;
    }

    // empty data
    std::shared_ptr<arrow::RecordBatch> restored;
    if (ArrowIpcSerializer::Deserialize("", &restored) != -1) {
        printf("FAIL: Deserialize('') should return -1\n");
        return -1;
    }

    // invalid data
    if (ArrowIpcSerializer::Deserialize("not arrow ipc", &restored) != -1) {
        printf("FAIL: Deserialize(garbage) should return -1\n");
        return -1;
    }

    printf("PASS: Error handling OK\n");
    return 0;
}

static bool GuidEqual(const Guid& a, const Guid& b) { return std::memcmp(&a, &b, sizeof(Guid)) == 0; }

class MockOperatorCatalog : public IOperatorCatalog {
 public:
    OperatorStatus QueryStatus(const std::string&, const std::string&) override { return OperatorStatus::kNotFound; }

    UpsertResult UpsertBatch(const std::vector<flowsql::OperatorMeta>& operators) override {
        UpsertResult result;
        batches.push_back(operators);
        result.success_count = static_cast<int32_t>(operators.size());
        return result;
    }

    int SetActive(const std::string&, const std::string&, bool) override { return 0; }

    std::vector<std::vector<flowsql::OperatorMeta>> batches;
};

class MockQuerier : public IQuerier {
 public:
    explicit MockQuerier(MockOperatorCatalog* catalog) : catalog_(catalog) {}

    int Traverse(const Guid&, fntraverse) override { return 0; }

    void* First(const Guid& iid) override {
        if (GuidEqual(iid, IID_OPERATOR_CATALOG)) return catalog_;
        return nullptr;
    }

 private:
    MockOperatorCatalog* catalog_;
};

static size_t CountBridgeOperators(BridgePlugin* plugin) {
    size_t count = 0;
    plugin->TraverseOperators([&](IOperator*) {
        ++count;
        return 0;
    });
    return count;
}

// ============================================================
// 测试 5: Bridge Start/Refresh 同步 Catalog（不走 HTTP）
// ============================================================
int test_bridge_sync_catalog() {
    printf("\n=== Test: Bridge sync operators to catalog ===\n");

    httplib::Server server;
    std::string payload = R"([
        {"builtin":false,"category":"ml","name":"clean","description":"clean rows"},
        {"builtin":false,"category":"ml","name":"enrich","description":"enrich rows"}
    ])";
    server.Get("/operators/python/list",
               [&](const httplib::Request&, httplib::Response& res) { res.set_content(payload, "application/json"); });

    int worker_port = server.bind_to_any_port("127.0.0.1");
    if (worker_port <= 0) {
        printf("FAIL: failed to bind mock worker\n");
        return -1;
    }
    std::thread server_thread([&]() { server.listen_after_bind(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    MockOperatorCatalog mock_catalog;
    MockQuerier querier(&mock_catalog);
    BridgePlugin plugin;
    std::string opt = "worker_host=127.0.0.1;worker_port=" + std::to_string(worker_port);
    if (plugin.Option(opt.c_str()) != 0) {
        printf("FAIL: BridgePlugin::Option failed\n");
        server.stop();
        server_thread.join();
        return -1;
    }
    if (plugin.Load(&querier) != 0) {
        printf("FAIL: BridgePlugin::Load failed\n");
        server.stop();
        server_thread.join();
        return -1;
    }
    if (plugin.Start() != 0) {
        printf("FAIL: BridgePlugin::Start failed\n");
        server.stop();
        server_thread.join();
        return -1;
    }

    if (mock_catalog.batches.size() != 1) {
        printf("FAIL: expected 1 upsert batch at start, got %zu\n", mock_catalog.batches.size());
        server.stop();
        server_thread.join();
        return -1;
    }
    if (mock_catalog.batches[0].size() != 2) {
        printf("FAIL: expected 2 operators in first batch, got %zu\n", mock_catalog.batches[0].size());
        server.stop();
        server_thread.join();
        return -1;
    }
    if (mock_catalog.batches[0][0].source != "bridge" || mock_catalog.batches[0][0].type != "python") {
        printf("FAIL: expected source=bridge,type=python, got source=%s type=%s\n",
               mock_catalog.batches[0][0].source.c_str(), mock_catalog.batches[0][0].type.c_str());
        server.stop();
        server_thread.join();
        return -1;
    }

    payload = R"([{"builtin":false,"category":"ml","name":"clean","description":"clean rows v2"}])";
    if (plugin.Refresh() != 0) {
        printf("FAIL: BridgePlugin::Refresh failed\n");
        server.stop();
        server_thread.join();
        return -1;
    }
    if (mock_catalog.batches.size() != 2) {
        printf("FAIL: expected 2 upsert batches after refresh, got %zu\n", mock_catalog.batches.size());
        server.stop();
        server_thread.join();
        return -1;
    }
    if (mock_catalog.batches[1].size() != 1) {
        printf("FAIL: expected 1 operator in refresh batch, got %zu\n", mock_catalog.batches[1].size());
        server.stop();
        server_thread.join();
        return -1;
    }

    plugin.Stop();
    plugin.Unload();
    server.stop();
    server_thread.join();
    printf("PASS: Bridge synced operators via IOperatorCatalog\n");
    return 0;
}

// ============================================================
// 测试 6: 并发 Refresh/Find 不应出现空读或失败
// ============================================================
int test_bridge_concurrent_refresh_find() {
    printf("\n=== Test: Bridge concurrent refresh/find ===\n");

    httplib::Server server;
    const std::string payload = R"([
        {"builtin":false,"category":"ml","name":"clean","description":"clean rows"},
        {"builtin":false,"category":"ml","name":"enrich","description":"enrich rows"}
    ])";
    server.Get("/operators/python/list",
               [&](const httplib::Request&, httplib::Response& res) { res.set_content(payload, "application/json"); });

    int worker_port = server.bind_to_any_port("127.0.0.1");
    if (worker_port <= 0) {
        printf("FAIL: failed to bind mock worker\n");
        return -1;
    }
    std::thread server_thread([&]() { server.listen_after_bind(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    MockOperatorCatalog mock_catalog;
    MockQuerier querier(&mock_catalog);
    BridgePlugin plugin;
    std::string opt = "worker_host=127.0.0.1;worker_port=" + std::to_string(worker_port);
    if (plugin.Option(opt.c_str()) != 0 || plugin.Load(&querier) != 0 || plugin.Start() != 0) {
        printf("FAIL: bridge init failed\n");
        server.stop();
        server_thread.join();
        return -1;
    }

    std::atomic<int> find_failures{0};
    std::atomic<int> refresh_failures{0};
    std::thread find_thread([&]() {
        for (int i = 0; i < 3000; ++i) {
            auto op = plugin.FindOperator("ml", "clean");
            if (!op || op->Name() != "clean") {
                find_failures.fetch_add(1);
            }
        }
    });
    std::thread refresh_thread([&]() {
        for (int i = 0; i < 50; ++i) {
            if (plugin.Refresh() != 0) {
                refresh_failures.fetch_add(1);
            }
        }
    });

    find_thread.join();
    refresh_thread.join();

    if (find_failures.load() != 0 || refresh_failures.load() != 0) {
        printf("FAIL: find_failures=%d refresh_failures=%d\n", find_failures.load(), refresh_failures.load());
        plugin.Stop();
        plugin.Unload();
        server.stop();
        server_thread.join();
        return -1;
    }

    if (CountBridgeOperators(&plugin) != 2) {
        printf("FAIL: expected 2 operators after concurrent refresh, got %zu\n", CountBridgeOperators(&plugin));
        plugin.Stop();
        plugin.Unload();
        server.stop();
        server_thread.join();
        return -1;
    }

    plugin.Stop();
    plugin.Unload();
    server.stop();
    server_thread.join();
    printf("PASS: Bridge concurrent refresh/find OK\n");
    return 0;
}

// ============================================================
// 测试 7: 重复注册项与重复 Refresh 不应导致累积
// ============================================================
int test_bridge_refresh_no_accumulation() {
    printf("\n=== Test: Bridge refresh no accumulation ===\n");

    httplib::Server server;
    const std::string payload = R"([
        {"builtin":false,"category":"ml","name":"clean","description":"clean rows"},
        {"builtin":false,"category":"ml","name":"clean","description":"clean rows duplicated"},
        {"builtin":false,"category":"ml","name":"enrich","description":"enrich rows"}
    ])";
    server.Get("/operators/python/list",
               [&](const httplib::Request&, httplib::Response& res) { res.set_content(payload, "application/json"); });

    int worker_port = server.bind_to_any_port("127.0.0.1");
    if (worker_port <= 0) {
        printf("FAIL: failed to bind mock worker\n");
        return -1;
    }
    std::thread server_thread([&]() { server.listen_after_bind(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    MockOperatorCatalog mock_catalog;
    MockQuerier querier(&mock_catalog);
    BridgePlugin plugin;
    std::string opt = "worker_host=127.0.0.1;worker_port=" + std::to_string(worker_port);
    if (plugin.Option(opt.c_str()) != 0 || plugin.Load(&querier) != 0 || plugin.Start() != 0) {
        printf("FAIL: bridge init failed\n");
        server.stop();
        server_thread.join();
        return -1;
    }

    if (CountBridgeOperators(&plugin) != 2) {
        printf("FAIL: expected deduped operator count=2, got %zu\n", CountBridgeOperators(&plugin));
        plugin.Stop();
        plugin.Unload();
        server.stop();
        server_thread.join();
        return -1;
    }

    for (int i = 0; i < 20; ++i) {
        if (plugin.Refresh() != 0) {
            printf("FAIL: refresh failed at loop %d\n", i);
            plugin.Stop();
            plugin.Unload();
            server.stop();
            server_thread.join();
            return -1;
        }
    }

    if (CountBridgeOperators(&plugin) != 2) {
        printf("FAIL: expected operator count remain 2, got %zu\n", CountBridgeOperators(&plugin));
        plugin.Stop();
        plugin.Unload();
        server.stop();
        server_thread.join();
        return -1;
    }

    if (mock_catalog.batches.empty()) {
        printf("FAIL: expected upsert batches, got none\n");
        plugin.Stop();
        plugin.Unload();
        server.stop();
        server_thread.join();
        return -1;
    }
    if (mock_catalog.batches.back().size() != 2) {
        printf("FAIL: expected last upsert batch size=2, got %zu\n", mock_catalog.batches.back().size());
        plugin.Stop();
        plugin.Unload();
        server.stop();
        server_thread.join();
        return -1;
    }

    plugin.Stop();
    plugin.Unload();
    server.stop();
    server_thread.join();
    printf("PASS: Bridge refresh dedupe/no-accumulation OK\n");
    return 0;
}

// ============================================================
int main() {
    printf("========================================\n");
    printf("  FlowSQL Bridge Tests\n");
    printf("========================================\n");

    int failures = 0;
    if (test_arrow_ipc_serializer() != 0) failures++;
    if (test_dataframe_ipc_roundtrip() != 0) failures++;
    if (test_empty_batch() != 0) failures++;
    if (test_error_handling() != 0) failures++;
    if (test_bridge_sync_catalog() != 0) failures++;
    if (test_bridge_concurrent_refresh_find() != 0) failures++;
    if (test_bridge_refresh_no_accumulation() != 0) failures++;
    if (test_bridge_cancellation() != 0) failures++;

    printf("\n========================================\n");
    if (failures == 0) {
        printf("  All tests PASSED\n");
    } else {
        printf("  %d test(s) FAILED\n", failures);
    }
    printf("========================================\n");

    return failures;
}
