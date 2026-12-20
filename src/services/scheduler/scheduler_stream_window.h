// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <framework/core/sql_aggregation.h>
#include <framework/interfaces/iblock_stream_acknowledgement.h>
#include <framework/interfaces/iblock_stream_channel.h>
#include <framework/interfaces/iresult_sink.h>
#include <framework/interfaces/istream_window.h>

namespace flowsql {
class BlockTransformRunControl;
namespace scheduler {
// Reader and writer are leased by the scheduler for the entire execution.
struct StreamWindowExecution {
    AggregatePlan plan;
    WindowBinding binding;
    IWindowSource* owner = nullptr;
    IBlockStreamAcknowledgement* acknowledger = nullptr;
    std::string code, stage;
    WindowLimits limits;
    WindowProgress progress;
    uint64_t source_batches = 0, acknowledged_batches = 0, unacknowledged_rows = 0;
    std::map<int32_t, int64_t> acknowledged_offsets, pending_offsets;
    struct Delivery {
        int64_t start, end;
        std::string status;
        uint64_t source_batch, first_row, rows, confirmed;
    };
    std::optional<Delivery> last_delivery;
    enum class Phase { Restore, Intent, Delivery, Candidate, Publish, Stopping, Stopped };
    using Checkpoint = std::function<int(Phase, StreamAggregation&)>;
    int Run(IBlockStreamChannel* reader, IResultSinkWriter* writer, BlockTransformRunControl* control,
            const std::function<void()>& publish, const Checkpoint& checkpoint = {});
    std::string Summary() const;
    int Bind(const std::shared_ptr<const AggregateQuery>& query, IBlockStreamChannel* definition,
             IResultSinkWriter* writer, BlockTransformRunControl* control);
    int Acquire(IBlockStreamChannel* reader, IResultSinkWriter* writer);
    int Fail(int rc, const char* reason, const char* phase);
};
}  // namespace scheduler
}  // namespace flowsql
