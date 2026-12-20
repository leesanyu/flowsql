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
    int Run(IBlockStreamChannel* reader, IResultSinkWriter* writer, BlockTransformRunControl* control,
            const std::function<void()>& publish);
    std::string Summary() const;
    int Open(const std::shared_ptr<const AggregateQuery>& query, IBlockStreamChannel* reader, IResultSinkWriter* writer,
             BlockTransformRunControl* control);
    int Fail(int rc, const char* reason, const char* phase);
};
}  // namespace scheduler
}  // namespace flowsql
