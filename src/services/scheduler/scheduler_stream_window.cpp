// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "scheduler_stream_window.h"

#include <arrow/api.h>
#include <framework/core/pipeline.h>
#include <framework/interfaces/iblock_stream_schema.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <cerrno>
#include <set>
#include <string>
#include <vector>

namespace flowsql::scheduler {
int StreamWindowExecution::Fail(int rc, const char* reason, const char* phase) {
    code = reason;
    stage = phase;
    return rc;
}

int StreamWindowExecution::Bind(const std::shared_ptr<const AggregateQuery>& query, IBlockStreamChannel* definition,
                                IResultSinkWriter* writer, BlockTransformRunControl* control,
                                IBlockTransformTask* transform_task) {
    if (!control) return Fail(EINVAL, "ASYNC_EXECUTION_REQUIRED", "request");
    std::string reason;
    auto input = dynamic_cast<IBlockStreamSchema&>(*definition).ArrowSchema();
    if (!input || !BindAggregation(query, input, &plan, &reason))
        return Fail(EINVAL, "WINDOW_BIND_FAILED", "aggregate_bind");
    transform = transform_task;
    transform_output = plan.output;
    if (transform) {
        try {
            const int rc = transform->Open(plan.output, &transform_output);
            if (rc != 0 || !transform_output) {
                try {
                    detail = transform->LastError();
                } catch (...) {
                    detail = "window transform Open failed";
                }
                return Fail(rc != 0 ? rc : EPROTO, "WINDOW_TRANSFORM_OPEN_FAILED", "transform_open");
            }
        } catch (const std::exception& ex) {
            detail = ex.what();
            return Fail(EIO, "WINDOW_TRANSFORM_OPEN_FAILED", "transform_open");
        } catch (...) {
            detail = "unknown transform Open exception";
            return Fail(EIO, "WINDOW_TRANSFORM_OPEN_FAILED", "transform_open");
        }
    }
    const int rc = writer->Open(transform_output);
    return rc ? Fail(rc, "WINDOW_SINK_OPEN_FAILED", "sink_open") : 0;
}

int StreamWindowExecution::Acquire(IBlockStreamChannel* reader, IResultSinkWriter* writer) {
    owner = dynamic_cast<IWindowSource*>(reader);
    acknowledger = dynamic_cast<IBlockStreamAcknowledgement*>(reader);
    auto* schema = dynamic_cast<IBlockStreamSchema*>(reader);
    if (!owner || !acknowledger || !schema) return Fail(ENOTSUP, "WINDOW_SOURCE_UNSUPPORTED", "source_resolve");
    if (!plan.input->Equals(schema->ArrowSchema(), true))
        return Fail(ESTALE, "WINDOW_SCHEMA_CHANGED", "aggregate_bind");
    int rc = owner->AcquireWindows(*writer, &binding);
    if (rc == ENOTSUP) return Fail(rc, "WINDOW_EVENT_SINK_REQUIRED", "sink_resolve");
    if (rc == ELOOP) return Fail(rc, "WINDOW_SAME_TOPIC", "source_resolve");
    if (rc || binding.partitions.empty() || binding.ownership.empty() ||
        std::set<int32_t>(binding.partitions.begin(), binding.partitions.end()).size() != binding.partitions.size())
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
    count("state_bytes", progress.state_bytes);
    count("source_batches", source_batches);
    count("acknowledged_batches", acknowledged_batches);
    count("unacknowledged_rows", unacknowledged_rows);
    count("transform_batches", transform_batches);
    count("transform_rows", transform_rows);
    w.Key("transform");
    w.StartObject();
    w.Key("enabled");
    w.Bool(transform != nullptr);
    if (!code.empty() && stage.rfind("transform", 0) == 0) {
        w.Key("code");
        w.String(code.c_str());
        w.Key("stage");
        w.String(stage.c_str());
        if (!detail.empty()) {
            w.Key("detail");
            w.String(detail.c_str());
        }
    }
    w.EndObject();
    auto positions = [&](const char* key, const auto& offsets) {
        w.Key(key);
        w.StartArray();
        for (const auto& [partition, offset] : offsets) {
            w.StartObject();
            w.Key("partition");
            w.Int(partition);
            w.Key("next_offset");
            w.Int64(offset);
            w.EndObject();
        }
        w.EndArray();
    };
    positions("acknowledged_offsets", acknowledged_offsets);
    positions("pending_offsets", pending_offsets);
    if (last_delivery) {
        const auto& page = *last_delivery;
        w.Key("last_delivery");
        w.StartObject();
        count("source_batch", page.source_batch);
        count("first_row", page.first_row);
        count("rows", page.rows);
        count("confirmed_rows", page.confirmed);
        w.Key("window_start");
        w.Int64(page.start);
        w.Key("window_end");
        w.Int64(page.end);
        w.Key("window_status");
        w.String(page.status.c_str());
        w.EndObject();
    }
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
                               BlockTransformRunControl* control, const std::function<void()>& publish,
                               const Checkpoint& checkpoint) {
    auto record = [&](Phase phase, StreamAggregation& windows) {
        if (!checkpoint) return 0;
        const int rc = checkpoint(phase, windows);
        if (!rc) return 0;
        if (phase == Phase::Restore) return Fail(rc, "WINDOW_CHECKPOINT_INVALID", "checkpoint_restore");
        return Fail(rc, "WINDOW_CHECKPOINT_FAILED", "checkpoint_persist");
    };
    auto cancelled = [&] { return control->cancel_requested.load(); };
    auto cancel = [&] { return Fail(ECANCELED, "CANCELLED", "cancel"); };
    auto assignment = [&] {
        const int rc = owner->CheckAssignment(binding.ownership);
        return rc ? Fail(rc, "WINDOW_ASSIGNMENT_LOST", "source_assignment") : 0;
    };
    auto deliver = [&](const std::shared_ptr<arrow::RecordBatch>& batch, StreamAggregation& windows) -> WindowReceipt {
        if (cancelled() || assignment() || cancelled()) return {0, false};
        std::shared_ptr<arrow::RecordBatch> delivery_batch = batch;
        if (transform) {
            std::vector<BlockTransformOutput> outputs;
            int transform_rc = 0;
            try {
                transform_rc = transform->ProcessBlock(batch, 0, &outputs);
            } catch (const std::exception& ex) {
                detail = ex.what();
                Fail(EIO, "WINDOW_TRANSFORM_FAILED", "transform");
                return {0, false};
            } catch (...) {
                detail = "unknown transform ProcessBlock exception";
                Fail(EIO, "WINDOW_TRANSFORM_FAILED", "transform");
                return {0, false};
            }
            if (transform_rc != static_cast<int>(BlockTransformStatus::kContinue) || outputs.size() != 1 ||
                !outputs.front().batch || outputs.front().batch->num_rows() != batch->num_rows() ||
                !outputs.front().batch->schema()->Equals(*transform_output, true)) {
                if (transform_rc != 0) {
                    try {
                        detail = transform->LastError();
                    } catch (...) {
                        detail = "transform ProcessBlock failed";
                    }
                } else if (outputs.size() != 1) {
                    detail = "window transform must return exactly one output batch";
                } else if (!outputs.front().batch) {
                    detail = "window transform returned a null output batch";
                } else if (outputs.front().batch->num_rows() != batch->num_rows()) {
                    detail = "window transform changed row count";
                } else {
                    detail = "window transform returned an unexpected schema";
                }
                Fail(EINVAL, "WINDOW_TRANSFORM_CONTRACT", "transform");
                return {0, false};
            }
            for (int i = 0; i < batch->num_columns(); ++i) {
                const auto& input_field = batch->schema()->field(i);
                const auto& output_field = outputs.front().batch->schema()->field(i);
                if (input_field->name() != output_field->name() || !input_field->type()->Equals(output_field->type()) ||
                    !outputs.front().batch->column(i)->Equals(batch->column(i))) {
                    detail = "window transform changed input columns or row order";
                    Fail(EINVAL, "WINDOW_TRANSFORM_CONTRACT", "transform");
                    return {0, false};
                }
            }
            delivery_batch = outputs.front().batch;
            ++transform_batches;
            transform_rows += static_cast<uint64_t>(delivery_batch->num_rows());
        }
        const auto before = writer->Report();
        // Flush delivers one page of one nonempty window at a time.
        auto boundary = [&](const char* name) {
            return std::static_pointer_cast<arrow::Int64Array>(batch->GetColumnByName(name))->Value(0);
        };
        auto status = std::static_pointer_cast<arrow::StringArray>(batch->GetColumnByName("window_status"));
        last_delivery = Delivery{boundary("window_start"),
                                 boundary("window_end"),
                                 status->GetString(0),
                                 source_batches,
                                 before.input_rows + 1,
                                 static_cast<uint64_t>(batch->num_rows()),
                                 0};
        if (record(Phase::Delivery, windows)) return {0, false};
        // Expose the page and pending source positions before the synchronous write can stall.
        publish();
        int rc;
        try {
            rc = writer->Write(delivery_batch);
        } catch (const std::exception&) {
            rc = Fail(EIO, "WINDOW_DELIVERY_FAILED", "sink_deliver");
        }
        const auto after = writer->Report();
        const auto size = static_cast<uint64_t>(delivery_batch->num_rows());
        const auto confirmed = after.confirmed_rows - before.confirmed_rows;
        const auto unknown = after.unknown_rows - before.unknown_rows;
        const auto unsent = after.not_sent_rows - before.not_sent_rows;
        const auto rolled = after.rolled_back_rows - before.rolled_back_rows;
        if (confirmed > size || unknown > size - confirmed || unsent > size - confirmed - unknown ||
            rolled > size - confirmed - unknown - unsent || (!rc && after.input_rows - before.input_rows != size)) {
            Fail(EPROTO, "WINDOW_RECEIPT_INVALID", "sink_deliver");
            return {0, false};
        }
        last_delivery->confirmed = confirmed;
        return {static_cast<int64_t>(confirmed), rc == 0 && confirmed == size};
    };
    StreamAggregation windows(
        plan, binding.partitions, limits,
        [&](const auto& batch) {
            progress = windows.Progress();
            return deliver(batch, windows);
        },
        cancelled);
    if (int rc = record(Phase::Restore, windows)) return rc;
    acknowledged_offsets = binding.starts;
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
        ++source_batches;
        unacknowledged_rows = event.batch->num_rows();
        // The acquired block must be released once, including on plugin exceptions.
        int rc;
        bool committing = false;
        try {
            WindowBatch batch{event.batch, {}};
            rc = owner->DescribeWindowBatch(&batch);
            pending_offsets = std::move(batch.next_offsets);
            if (rc) rc = Fail(rc, "WINDOW_ASSIGNMENT_LOST", "source_assignment");
            if (!rc) rc = record(Phase::Intent, windows);
            if (!rc) rc = computed(windows.Process(batch));
            if (!rc) rc = record(Phase::Candidate, windows);
            if (!rc) rc = assignment();
            if (cancelled()) rc = cancel();
            if (!rc) {
                committing = true;
                const int ack = acknowledger->AcknowledgeBlock(event.batch);
                if (ack) {
                    rc = Fail(ack, ack == ETIMEDOUT ? "WINDOW_COMMIT_UNKNOWN" : "WINDOW_COMMIT_FAILED", "source_ack");
                } else {
                    for (const auto& [partition, offset] : pending_offsets) acknowledged_offsets[partition] = offset;
                    pending_offsets.clear();
                    ++acknowledged_batches;
                    unacknowledged_rows = 0;
                    rc = record(Phase::Publish, windows);
                }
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
    if (int rc = record(Phase::Stopping, windows)) return rc;
    if (int rc = computed(windows.Stop())) return rc;
    update();
    if (cancelled()) return cancel();
    if (transform && transform_batches != 0) {
        std::vector<BlockTransformOutput> outputs;
        int rc = 0;
        try {
            rc = transform->Flush(&outputs);
        } catch (const std::exception& ex) {
            detail = ex.what();
            return Fail(EIO, "WINDOW_TRANSFORM_FAILED", "transform_flush");
        } catch (...) {
            detail = "unknown transform Flush exception";
            return Fail(EIO, "WINDOW_TRANSFORM_FAILED", "transform_flush");
        }
        if (rc != 0 || !outputs.empty()) {
            try {
                detail = transform->LastError();
            } catch (...) {
                detail = "window transform Flush failed";
            }
            return Fail(rc != 0 ? rc : EINVAL, "WINDOW_TRANSFORM_CONTRACT", "transform_flush");
        }
    }
    const int rc = writer->Finish();
    if (cancelled()) return cancel();
    return rc ? Fail(rc, "WINDOW_DRAIN_FAILED", "sink_finish") : record(Phase::Stopped, windows);
}
}  // namespace flowsql::scheduler
