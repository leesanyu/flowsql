// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/type_fwd.h>
#include <framework/interfaces/iresult_sink.h>
#include <map>
#include <vector>

namespace flowsql {
// Read-only capabilities on registered definitions. Discovery never opens a reader or a writer.
interface IWindowSourceDefinition {
    virtual ~IWindowSourceDefinition() = default;
    virtual bool SupportsPartitionedWindows() const = 0;
};
interface IWindowSinkFactory : IResultSinkFactory {
    // Only claim targets whose Write synchronously reports per-batch delivery.
    virtual bool SupportsWindowTarget(const std::string& target) = 0;
};

struct WindowBinding {
    std::vector<int32_t> partitions;
    std::string ownership;
    std::string commit_policy, offset_reset;
    uint64_t channel_revision = 0, connection_revision = 0;
    // A durable window requests explicit full assignment. Empty starts select the
    // initial group positions, otherwise every start must match the broker.
    bool checkpoint = false;
    std::map<int32_t, int64_t> starts{};
    std::string source_cluster{}, target_cluster{};
};
struct WindowBatch {
    std::shared_ptr<arrow::RecordBatch> rows;
    std::shared_ptr<arrow::Int32Array> partitions;
    // Next position per partition when the source exposes numerical offsets.
    std::map<int32_t, int64_t> next_offsets{};
};

// One exclusive reader holds a complete assignment until release. The exact PollBlock batch
// identifies the outstanding source positions for both AcknowledgeBlock and ReleaseBlock.
interface IWindowSource {
    virtual ~IWindowSource() = default;
    virtual int AcquireWindows(const IResultSinkWriter& writer, WindowBinding* binding) = 0;
    virtual int CheckAssignment(const std::string& ownership) = 0;
    // Input is the outstanding rows. Fill partition identities and available offsets.
    virtual int DescribeWindowBatch(WindowBatch * batch) = 0;
};
}  // namespace flowsql
