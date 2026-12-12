// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <framework/core/sql_aggregation.h>

namespace flowsql {
struct IDatabaseChannel;
struct SqlStatement;
namespace scheduler {
// Contains the executed data query, excluding schema discovery. No retry on a failed source query.
struct AggregateExecution {
    AggregatePlan plan;
    bool source_computed = false;
    std::string source_sql;
};
AggregateBatch ComputeDatabaseAggregation(IDatabaseChannel* source, const SqlStatement& stmt,
                                          AggregateExecution* execution, uint64_t budget_bytes,
                                          const std::function<bool()>& interrupted);
}  // namespace scheduler
}  // namespace flowsql
