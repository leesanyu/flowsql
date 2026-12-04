// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/iaccess_tools.h>
#include <atomic>
#include <chrono>

namespace flowsql::access {
struct CorrelationBudget {
    uint64_t max_rows;
    uint64_t max_bytes;
    std::chrono::steady_clock::time_point deadline;
    const std::atomic_bool* cancelled;
};
// Complete, owned F1 results and a gateway-validated request. No source IO.
// compare is an equality-based full outer comparison; duplicate matches are retained.
// Produces current fields/typed rows, input bases and explicit output field lineage.
__attribute__((visibility("default"))) dataset::Json Correlate(const dataset::Value& left, const dataset::Value& right,
                                                               const dataset::Value& request,
                                                               const CorrelationBudget& budget);
}  // namespace flowsql::access
