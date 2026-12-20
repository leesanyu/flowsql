// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/result.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace arrow {
class Schema;
class RecordBatch;
}  // namespace arrow

namespace flowsql {
struct WindowBatch;
struct BoundFilterExpr;
struct FilterExpr;

enum class AggregateKind { Key, Start, End, Status, Count, Sum, Avg, Min, Max };

struct AggregateColumn {
    AggregateKind kind;
    std::string field;  // COUNT(*) has no input field.
    std::string name;
};

struct AggregateQuery {
    std::vector<AggregateColumn> columns;
    std::vector<std::string> keys;
    std::string time_field;
    std::string unit;
    int64_t width_ms = 0;
    bool explicit_delay = false;
    int64_t delay_ms = 0;
    std::shared_ptr<FilterExpr> filter;
};

struct AggregatePlan {
    std::shared_ptr<const AggregateQuery> query;
    std::shared_ptr<arrow::Schema> input, output;
    std::shared_ptr<const BoundFilterExpr> filter;
    std::vector<int> fields;  // SELECT order, -1 for generated columns.
    std::vector<int> keys;
    int time_field = -1;
    std::string unit;
};

bool BindAggregation(const std::shared_ptr<const AggregateQuery>& query, const std::shared_ptr<arrow::Schema>& schema,
                     AggregatePlan* plan, std::string* error);

// A successful null batch denotes EOF. No result is returned on read, budget or cancellation errors.
using AggregateBatch = arrow::Result<std::shared_ptr<arrow::RecordBatch>>;
AggregateBatch ComputeAggregation(const AggregatePlan& plan, const std::function<AggregateBatch()>& next,
                                  uint64_t budget_bytes, const std::function<bool()>& interrupted);

struct WindowLimits {
    uint64_t max_groups = 65536;
    uint64_t state_bytes = 64 * 1024 * 1024;
};
struct WindowProgress {
    std::optional<int64_t> watermark_ms;
    uint64_t partitions_without_progress = 0, active_groups = 0, state_bytes = 0;
    uint64_t closed_rows = 0, stopped_rows = 0;
};
struct WindowReceipt {
    int64_t confirmed;
    bool success;
};
// Synchronous delivery bounds in-flight data. A failed receipt is terminal, even when partially confirmed.
using DeliverWindows = std::function<WindowReceipt(const std::shared_ptr<arrow::RecordBatch>&)>;
class StreamAggregation {
 public:
    StreamAggregation(AggregatePlan plan, const std::vector<int32_t>& partitions, WindowLimits limits,
                      DeliverWindows deliver, std::function<bool()> interrupted);
    ~StreamAggregation();
    arrow::Status Process(const WindowBatch& batch);
    arrow::Status Stop();
    WindowProgress Progress() const;
    // The checkpoint is an opaque, self-contained snapshot of active windows and source progress.
    std::string SerializeCheckpoint() const;
    arrow::Status RestoreCheckpoint(const std::string& checkpoint);

 private:
    struct State;
    std::unique_ptr<State> state_;
};
}  // namespace flowsql
