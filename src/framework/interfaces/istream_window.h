// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/type_fwd.h>
#include <framework/interfaces/iblock_transform_operator.h>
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

// {0x6d1f0c34-8b8f-4d6b-a91e-3d0f6aa3b1c2}
const Guid IID_WINDOW_BATCH_OPERATOR = {0x6d1f0c34, 0x8b8f, 0x4d6b, {0xa9, 0x1e, 0x3d, 0x0f, 0x6a, 0xa3, 0xb1, 0xc2}};

struct WindowBatchOperatorCapabilities {
    bool single_batch = false;
    bool stateless = false;
    bool preserves_order = false;
    bool one_to_one = false;
};

// Optional provider capability for a window-after transform. The scheduler checks this
// before acquiring the source; the task itself is still created through the block-transform ABI.
interface IWindowBatchOperator {
    virtual ~IWindowBatchOperator() = default;
    virtual WindowBatchOperatorCapabilities WindowCapabilities() const = 0;
};
}  // namespace flowsql
