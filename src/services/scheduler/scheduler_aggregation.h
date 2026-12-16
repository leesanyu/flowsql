// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <framework/core/sql_aggregation.h>

namespace flowsql {
struct IDatabaseChannel;
struct SqlStatement;
namespace scheduler {
// Finite local execution. Only database windows need a source projection.
struct AggregateExecution {
    AggregatePlan plan;
    std::string source_sql;
};
AggregateBatch ComputeDatabaseWindow(IDatabaseChannel* source, const SqlStatement& stmt, AggregateExecution* execution,
                                     uint64_t budget_bytes, const std::function<bool()>& interrupted);
}  // namespace scheduler
}  // namespace flowsql
