// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>

namespace arrow {
class RecordBatch;
}

namespace flowsql::testing {
// Test builds only. The synchronous Scheduler and its plugins share one probe per execution thread.
struct AggregateProbe {
    int queries = 0, aggregates = 0, operators = 0, snapshots = 0;
    int64_t rows = 0, bytes = 0;
    double aggregate_ms = 0, work_ms = 0, snapshot_ms = 0;
    bool active = false, shared = false;
    std::weak_ptr<arrow::RecordBatch> output;
};
__attribute__((visibility("default"))) AggregateProbe& Probe();

struct Timer {
    using Clock = std::chrono::steady_clock;
    double& elapsed;
    Clock::time_point start = Clock::now();
    ~Timer() { elapsed += std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }
};
}  // namespace flowsql::testing
