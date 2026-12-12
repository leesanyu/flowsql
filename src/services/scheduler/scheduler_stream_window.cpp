// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "scheduler_stream_window.h"

#include <arrow/api.h>
#include <framework/core/pipeline.h>
#include <framework/interfaces/iblock_stream_schema.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

namespace flowsql::scheduler {
int StreamWindowExecution::Fail(int rc, const char* reason, const char* phase) {
    code = reason;
    stage = phase;
    return rc;
}

int StreamWindowExecution::Open(const std::shared_ptr<const AggregateQuery>& query, IBlockStreamChannel* reader,
                                IResultSinkWriter* writer, BlockTransformRunControl* control) {
    if (!control) return Fail(EINVAL, "ASYNC_EXECUTION_REQUIRED", "request");
    owner = dynamic_cast<IKafkaWindowSource*>(reader);
    acknowledger = dynamic_cast<IBlockStreamAcknowledgement*>(reader);
    auto* schema = dynamic_cast<IBlockStreamSchema*>(reader);
    if (!owner || !acknowledger || !schema) return Fail(ENOTSUP, "WINDOW_SOURCE_UNSUPPORTED", "source_resolve");
    std::string reason;
    if (!BindAggregation(query, schema->ArrowSchema(), &plan, &reason))
        return Fail(EINVAL, "WINDOW_BIND_FAILED", "aggregate_bind");
    auto* sink = dynamic_cast<IKafkaWindowSink*>(writer);
    if (!sink) return Fail(ENOTSUP, "WINDOW_EVENT_SINK_REQUIRED", "sink_resolve");
    int rc = writer->Open(plan.output);
    if (rc) return Fail(rc, "WINDOW_SINK_OPEN_FAILED", "sink_open");
    KafkaWindowTarget target;
    if (sink->WindowTarget(&target)) return Fail(ENOTSUP, "WINDOW_EVENT_SINK_REQUIRED", "sink_resolve");
    rc = owner->AcquireWindows(target, &binding);
    if (rc == ELOOP) return Fail(rc, "WINDOW_SAME_TOPIC", "source_resolve");
    if (rc || binding.partitions.empty())
        return Fail(rc ? rc : EPROTO, "WINDOW_ASSIGNMENT_FAILED", "source_assignment");
    return 0;
}

std::string StreamWindowExecution::Summary() const {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> w(buffer);
    w.StartObject();
    auto count = [&](const char* name, uint64_t value) {
        w.Key(name);
        w.Uint64(value);
    };
    w.Key("watermark_ms");
    if (progress.watermark_ms)
        w.Int64(*progress.watermark_ms);
    else
        w.Null();
    count("delay_ms", plan.query->delay_ms);
    count("width_ms", plan.query->width_ms);
    count("partition_count", binding.partitions.size());
    count("partitions_without_progress", progress.partitions_without_progress);
    count("active_groups", progress.active_groups);
    count("closed_rows", progress.closed_rows);
    count("stopped_rows", progress.stopped_rows);
    count("max_groups", limits.max_groups);
    count("max_state_bytes", limits.state_bytes);
    count("source_channel_revision", binding.channel_revision);
    count("source_connection_revision", binding.connection_revision);
    w.Key("commit_policy");
    w.String(binding.commit_policy.c_str());
    w.Key("offset_reset");
    w.String(binding.offset_reset.c_str());
    w.EndObject();
    return buffer.GetString();
}

int StreamWindowExecution::Run(IBlockStreamChannel* reader, IResultSinkWriter* writer,
                               BlockTransformRunControl* control, const std::function<void()>& publish) {
    auto cancelled = [&] { return control->cancel_requested.load(); };
    auto cancel = [&] { return Fail(ECANCELED, "CANCELLED", "cancel"); };
    auto assignment = [&] {
        const int rc = owner->CheckAssignment();
        return rc ? Fail(rc, "WINDOW_ASSIGNMENT_LOST", "source_assignment") : 0;
    };
    auto deliver = [&](const std::shared_ptr<arrow::RecordBatch>& batch) -> WindowReceipt {
        if (cancelled() || assignment() || cancelled()) return {0, false};
        const auto before = writer->Report().confirmed_rows;
        int rc;
        try {
            rc = writer->Write(batch);
        } catch (const std::exception&) {
            rc = Fail(EIO, "WINDOW_DELIVERY_FAILED", "sink_deliver");
        }
        const auto after = writer->Report().confirmed_rows;
        return {static_cast<int64_t>(after - before), rc == 0};
    };
    StreamAggregation windows(plan, binding.partitions, limits, deliver, cancelled);
    auto update = [&] {
        progress = windows.Progress();
        publish();
    };
    auto computed = [&](const arrow::Status& status) {
        progress = windows.Progress();
        if (cancelled()) return cancel();
        if (status.ok()) return 0;
        if (!code.empty()) return EIO;
        if (status.IsIOError()) return Fail(EIO, "WINDOW_DELIVERY_FAILED", "sink_deliver");
        if (status.IsCapacityError()) return Fail(ENOSPC, "WINDOW_STATE_LIMIT", "aggregate_budget");
        if (status.message().rfind("window_late:", 0) == 0) return Fail(EINVAL, "WINDOW_LATE", "window_late");
        if (status.message().rfind("window_partition:", 0) == 0)
            return Fail(ESTALE, "WINDOW_ASSIGNMENT_LOST", "source_assignment");
        return Fail(EINVAL, "WINDOW_COMPUTE_FAILED", "aggregate_compute");
    };
    update();
    while (!control->stop_requested.load()) {
        if (cancelled()) return cancel();
        auto event = reader->PollBlock(100);
        if (event.kind == BlockPollEvent::kTimeout) {
            if (int rc = assignment()) return cancelled() ? cancel() : rc;
            continue;
        }
        if (event.kind != BlockPollEvent::kData) {
            if (cancelled()) return cancel();
            if (event.err == ESTALE) return Fail(ESTALE, "WINDOW_ASSIGNMENT_LOST", "source_assignment");
            return Fail(EIO, "WINDOW_READ_FAILED", "source_read");
        }
        // The acquired block must be released once, including on plugin exceptions.
        int rc;
        bool committing = false;
        try {
            rc = computed(windows.Process(event.batch));
            if (!rc) rc = assignment();
            if (cancelled()) rc = cancel();
            if (!rc) {
                committing = true;
                const int ack = acknowledger->AcknowledgeBlock(event.batch);
                if (ack)
                    rc = Fail(ack, ack == ETIMEDOUT ? "WINDOW_COMMIT_UNKNOWN" : "WINDOW_COMMIT_FAILED", "source_ack");
            }
        } catch (const std::exception&) {
            progress = windows.Progress();
            rc = committing ? Fail(EIO, "WINDOW_COMMIT_UNKNOWN", "source_ack")
                            : Fail(EIO, "WINDOW_COMPUTE_FAILED", "aggregate_compute");
        }
        const int released = reader->ReleaseBlock(event.batch);
        if (cancelled()) return cancel();
        if (rc) return rc;
        if (released) return Fail(released, "WINDOW_RELEASE_FAILED", "source_release");
        update();
    }
    if (cancelled()) return cancel();
    if (int rc = assignment()) return cancelled() ? cancel() : rc;
    if (int rc = computed(windows.Stop())) return rc;
    update();
    if (cancelled()) return cancel();
    const int rc = writer->Finish();
    if (cancelled()) return cancel();
    return rc ? Fail(rc, "WINDOW_DRAIN_FAILED", "sink_finish") : 0;
}
}  // namespace flowsql::scheduler
