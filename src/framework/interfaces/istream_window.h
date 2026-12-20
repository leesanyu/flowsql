// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/type_fwd.h>
#include <framework/interfaces/iresult_sink.h>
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
};
struct WindowBatch {
    std::shared_ptr<arrow::RecordBatch> rows;
    std::shared_ptr<arrow::Int32Array> partitions;
};

// One exclusive reader holds a complete assignment until release. The exact PollBlock batch
// identifies the outstanding source positions for both AcknowledgeBlock and ReleaseBlock.
interface IWindowSource {
    virtual ~IWindowSource() = default;
    virtual int AcquireWindows(const IResultSinkWriter& writer, WindowBinding* binding) = 0;
    virtual int CheckAssignment(const std::string& ownership) = 0;
    virtual int WindowPartitions(const std::shared_ptr<arrow::RecordBatch>& block,
                                 std::shared_ptr<arrow::Int32Array>* partitions) = 0;
};
}  // namespace flowsql
