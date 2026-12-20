// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/api.h>
#include <arrow/ipc/api.h>
#include <tests/test_task/aggregate_probe.h>
#include <future>
#include <set>

namespace flowsql::testing {
class BenchmarkOrders : public DataFrameChannel {
 public:
    BenchmarkOrders() : DataFrameChannel("dataframe", "orders") {}
    static inline thread_local int reads;
    int Read(IDataFrame* out) override {
        ++reads;
        return DataFrameChannel::Read(out);
    }
};

inline void PrepareOrders(IChannelRegistry* channels, int rows, int groups) {
    const auto schema = arrow::schema({arrow::field("store", arrow::int64()), arrow::field("amount", arrow::int64()),
                                       arrow::field("ts", arrow::int64())});
    auto orders = std::make_shared<BenchmarkOrders>();
    DataFrame frame;
    frame.FromArrow(arrow::RecordBatch::MakeEmpty(schema).ValueOrDie());
    assert(!orders->Open() && !orders->Write(&frame) && !channels->Register("orders", orders));
    arrow::Int64Builder store, amount, ts;
    for (auto* b : {&store, &amount, &ts}) assert(b->Reserve(rows).ok());
    for (int i = 0; i < rows; ++i) {
        store.UnsafeAppend(i % groups);
        amount.UnsafeAppend(i % 197);
        ts.UnsafeAppend(i / 100 % 288 * 300000);
    }
    frame.FromArrow(arrow::RecordBatch::Make(
        schema, rows, {store.Finish().ValueOrDie(), amount.Finish().ValueOrDie(), ts.Finish().ValueOrDie()}));
    assert(!orders->Write(&frame));
}

struct Sample {
    std::string middle, target;
    int64_t start, end;
    int reads;
    AggregateProbe probe;
};

inline int Benchmark(PluginLoader* loader, char** argv) {
    using namespace dataset;
    const bool split = std::string(argv[3]) == "split";
    const int rows = std::stoi(argv[4]), groups = std::stoi(argv[5]), parallel = std::stoi(argv[7]);
    const std::string kind = argv[6];
    const bool window = kind == "window", hist = window || kind == "hist";
    auto* channels = static_cast<IChannelRegistry*>(loader->First(IID_CHANNEL_REGISTRY));
    auto* scheduler = static_cast<ISchedulerControlService*>(loader->First(IID_SCHEDULER_CONTROL_SERVICE));
    auto* store = static_cast<ITaskResultStore*>(loader->First(IID_TASK_RESULT_STORE));
    auto* directory = static_cast<IOperatorCatalog*>(loader->First(IID_OPERATOR_CATALOG));
    assert(channels && scheduler && store && directory && !directory->SetActive("builtin", "passthrough", true));
    PrepareOrders(channels, rows, window ? 100 : groups);
    std::string query = "SELECT ";
    if (groups > 1) query += "store, ";
    if (window) query += "window_start, window_end, window_status, ";
    query += "AVG(amount) AS mean_amount FROM dataframe.orders";
    if (groups > 1) query += " GROUP BY store";
    if (window) query += " WINDOW TUMBLING(ts UNIT unix_ms, INTERVAL 5 MINUTE)";
    std::string chain = hist ? " USING statistic.hist WITH value_column='mean_amount', edges='[0,100,200]'"
                             : " USING builtin.passthrough";
    if (kind == "triple") chain += " THEN builtin.passthrough THEN builtin.passthrough";
    auto now = [] {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(Timer::Clock::now().time_since_epoch()).count();
    };
    auto submit = [&](const std::string& sql, const std::string& name) {
        auto request = task_results::Parse("{}");
        Set(request, "execution_id", name, request.GetAllocator());
        Set(request, "sql", sql + " INTO dataframe." + name, request.GetAllocator());
        std::string response;
        if (scheduler->ExecuteBatch(Encode(request).c_str(), &response)) throw std::runtime_error(sql + " " + response);
    };
    auto names = [&] {
        std::set<std::string> current;
        channels->List([&](const char* name, auto) { current.insert(name); });
        return current;
    };
    const auto baseline = names();
    for (int round = 0; round < 6; ++round) {
        std::promise<void> gate;
        auto ready = gate.get_future().share();
        std::vector<std::future<Sample>> jobs;
        auto expected = baseline;
        for (int i = 0; i < parallel; ++i) {
            const auto suffix = std::to_string(round) + "_" + std::to_string(i);
            const auto middle = "mid_" + suffix, target = "out_" + suffix;
            expected.insert(target);
            if (split) expected.insert(middle);
            jobs.emplace_back(std::async(std::launch::async, [&, middle, target] {
                Probe() = {};
                BenchmarkOrders::reads = 0;
                ready.wait();
                const auto start = now();
                if (split) {
                    submit(query, middle);
                    submit("SELECT * FROM dataframe." + middle + chain, target);
                } else
                    submit(query + chain, target);
                return Sample{middle, target, start, now(), BenchmarkOrders::reads, Probe()};
            }));
        }
        gate.set_value();
        std::vector<Sample> samples;
        for (auto& job : jobs) samples.push_back(job.get());
        assert(names() == expected);
        for (const auto& s : samples) {
            const auto& p = s.probe;
            assert(s.reads == 1 && p.aggregates == 1 && p.rows == groups && !p.active && (split || p.shared));
            assert(p.operators == (kind == "triple" ? 3 : 1) && p.snapshots == p.operators + 2 && p.bytes > 0);
            std::string digest;
            {
                DataFrame output;
                auto channel = channels->Get(s.target.c_str());
                assert(channel && !dynamic_cast<IDataFrameChannel*>(channel.get())->Read(&output));
                auto batch = output.ToArrow();
                assert(batch->num_rows() == (hist ? 2 : groups));
                if (hist) {
                    auto counts = batch->GetColumnByName("count");
                    assert(counts && std::stoi(counts->GetScalar(0).ValueOrDie()->ToString()) +
                                             std::stoi(counts->GetScalar(1).ValueOrDie()->ToString()) ==
                                         groups);
                }
                auto bytes =
                    arrow::ipc::SerializeRecordBatch(*batch, arrow::ipc::IpcWriteOptions::Defaults()).ValueOrDie();
                digest = Hash(batch->schema()->ToString(true) + bytes->ToString());
            }
            auto retire = [&](const std::string& id) {
                std::string response;
                assert(!channels->Unregister(id.c_str()));
                assert(!store->Query("retire", "{\"execution_id\":\"" + id + "\"}", &response));
            };
            retire(s.target);
            if (split) retire(s.middle);
            assert(p.output.expired());
            std::cout << "SAMPLE " << round << " " << s.start << " " << s.end << " " << p.aggregate_ms << " "
                      << p.work_ms << " " << p.snapshot_ms << " " << p.bytes << " " << s.reads << " " << p.aggregates
                      << " " << p.rows << " " << p.snapshots << " " << digest << std::endl;
        }
        assert(names() == baseline);
    }
    return 0;
}
}  // namespace flowsql::testing
