// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include "job_recovery.h"
#include "scheduler_stream_window.h"
#include "window_checkpoint_store.h"

namespace flowsql::scheduler::recovery {
inline Value WindowPositions(const std::map<int32_t, int64_t>& offsets, Alloc& a) {
    Value result(rapidjson::kArrayType);
    for (const auto& [partition, offset] : offsets) {
        Value row(rapidjson::kObjectType);
        row.AddMember("partition", partition, a).AddMember("next_offset", offset, a);
        result.PushBack(row, a);
    }
    return result;
}

inline std::string WindowPlan(IQuerier* q, const Value& previous, const Value& bindings, Json* plan,
                              const std::string& directory) {
    const auto& prior = previous["evidence"];
    const auto phase = Get(prior, "checkpoint_state");
    if ((phase != "candidate" && phase != "published") || !prior.HasMember("manifest") || !prior["manifest"].IsObject())
        return "窗口批次未完成或尾窗已停止，请核对交付和位点";
    if (!bindings.HasMember("kafka_source") || !bindings.HasMember("kafka_sink") || !bindings["operators"].Empty() ||
        Get(bindings["kafka_source"], "commit_policy") != "after_success")
        return "窗口来源或出口不支持恢复";
    const auto& m = prior["manifest"];
    const auto ref = Get(prior, "checkpoint_ref");
    std::string body;
    if (ref.size() != 64 || WindowCheckpointStore(directory).Read(Canonical(m), ref, &body))
        return "窗口检查点缺失或摘要不符";
    if (Get(m, "job_id").empty() || Get(m, "job_id") != Get(previous, "job_id") || !previous.HasMember("revision") ||
        !m.HasMember("revision") || m["revision"] != previous["revision"] ||
        Get(m, "bindings_hash") != Hash(Canonical(bindings)))
        return "窗口检查点任务、修订或计算计划已变化";
    const auto positions = Positions(m);
    const auto output = Get(m, "output");
    if (positions.empty() || !m.HasMember("confirmed_rows") || !m["confirmed_rows"].IsUint64() ||
        (m["confirmed_rows"].GetUint64() ? output != "confirmed" || Get(m, "publication_id").empty()
                                         : output != "none"))
        return "窗口输出确认不完整";
    auto* service = static_cast<IKafkaConnectionService*>(q->First(IID_KAFKA_CONNECTION_SERVICE));
    if (!service) return "窗口 Kafka 服务不可用";
    for (bool source : {true, false}) {
        const auto& binding = bindings[source ? "kafka_source" : "kafka_sink"];
        const auto name = source ? Text(bindings["sources"][0]) : Get(bindings, "sink");
        IKafkaClientSession* session = nullptr;
        std::string reason;
        if (service->OpenSession(name.c_str() + 6, source ? "source" : "sink", &session, &reason))
            return "窗口 Kafka 连接不可用";
        const auto release = [service](IKafkaClientSession* p) { service->ReleaseSession(p); };
        std::unique_ptr<IKafkaClientSession, decltype(release)> owner(session, release);
        const auto& actual = session->Snapshot();
        auto* verifier = dynamic_cast<IKafkaRecoverySession*>(session);
        if (!verifier || actual.channel_revision != binding["revision"].GetUint64() ||
            actual.connection_revision != binding["connection_revision"].GetUint64() ||
            actual.topic != Get(binding, "topic") || (source && actual.consumer_group != Get(binding, "group")) ||
            verifier->ClusterId() != Get(m, source ? "source_cluster" : "target_cluster"))
            return "窗口集群、通道或消费组与检查点不一致";
        if (source && verifier->VerifyCommitted(positions)) return "窗口分区、有效范围或消费组提交位点与检查点不一致";
    }
    auto& a = plan->GetAllocator();
    plan->CopyFrom(prior, a);
    Set(*plan, "method", "window_checkpoint", a);
    Set(*plan, "reason", "窗口状态、交付与完整分区提交位点已核实", a);
    return {};
}

// The task store is the publication point. An in-flight record replaces eligibility
// before Write. A candidate is durable before Kafka is allowed to commit.
class WindowRecovery {
    using Phase = StreamWindowExecution::Phase;

 public:
    WindowRecovery(Execution& execution, StreamWindowExecution& run, const std::string& directory)
        : execution_(execution), run_(run), store_(directory), bindings_hash_(Hash(Canonical(execution.bindings))) {}
    int Prepare() {
        run_.binding.checkpoint = true;
        if (!execution_.Automatic()) return 0;
        auto& e = execution_.evidence;
        if (Get(e, "method") != "window_checkpoint" || !e.HasMember("manifest")) return ESTALE;
        for (auto p : Positions(e["manifest"])) run_.binding.starts.emplace(p.partition, p.next_offset);
        return run_.binding.starts.empty() ? ESTALE : 0;
    }
    int Record(Phase phase, StreamAggregation& windows, const ResultSinkReport& report) {
        if (phase == Phase::Restore) return Restore(windows, report);
        auto& e = execution_.evidence;
        if (phase == Phase::Intent || phase == Phase::Stopping) {
            before_ = report.confirmed_rows;
            const bool stopping = phase == Phase::Stopping;
            Json next(rapidjson::kObjectType);
            auto& a = next.GetAllocator();
            for (const char* key : {"method", "actual_starts", "restored_generation"})
                if (e.HasMember(key)) Set(next, key, Copy(e[key], a), a);
            Set(next, "previous_ref", Get(e, "checkpoint_ref"), a);
            Set(next, "checkpoint_state", stopping ? "stopping" : "intent", a);
            Value m(rapidjson::kObjectType);
            Set(m, "job_id", execution_.run.job_id, a);
            Set(m, "run_id", SchedulerBatchRuntime::CurrentExecutionId(), a);
            Set(m, "bindings_hash", bindings_hash_, a);
            Set(m, "source_cluster", run_.binding.source_cluster, a);
            Set(m, "target_cluster", run_.binding.target_cluster, a);
            Set(m, "starts", WindowPositions(run_.acknowledged_offsets, a), a);
            Set(m, "positions", WindowPositions(stopping ? run_.acknowledged_offsets : run_.pending_offsets, a), a);
            Set(m, "publication_id", report.publication_id, a);
            Set(m, "output", "unknown", a);
            m.AddMember("revision", execution_.run.revision, a)
                .AddMember("generation", stopping ? generation_ : ++generation_, a)
                .AddMember("source_batch", run_.source_batches, a)
                .AddMember("first_row", before_ + 1, a);
            next.AddMember("manifest", m, a);
            e.Swap(next);
            return execution_.Save();
        }
        auto& a = e.GetAllocator();
        auto& m = e["manifest"];
        if (phase == Phase::Delivery) {
            const auto& d = *run_.last_delivery;
            Value page(rapidjson::kObjectType);
            page.AddMember("start", d.start, a)
                .AddMember("end", d.end, a)
                .AddMember("first_row", d.first_row, a)
                .AddMember("rows", d.rows, a);
            Set(page, "status", d.status, a);
            Set(m, "page", std::move(page), a);
            return execution_.Save();
        }
        if (phase == Phase::Publish) return Publish();
        const auto confirmed = report.confirmed_rows - before_;
        Set(m, "output", confirmed ? "confirmed" : "none", a);
        m.AddMember("confirmed_rows", confirmed, a);
        const auto progress = windows.Progress();
        m.AddMember("active_groups", progress.active_groups, a).AddMember("closed_rows", progress.closed_rows, a);
        if (progress.watermark_ms) m.AddMember("watermark_ms", *progress.watermark_ms, a);
        if (phase == Phase::Stopped) {
            Set(e, "checkpoint_state", "stopped", a);
            return execution_.Save();
        }
        const auto state = windows.SerializeCheckpoint();
        m.AddMember("state_bytes", state.size(), a);
        std::string ref;
        int rc = store_.Put(Canonical(m), state, &ref);
        if (rc) return rc;
        Set(e, "checkpoint_ref", ref, a);
        Set(e, "checkpoint_state", "candidate", a);
        return execution_.Save();
    }

 private:
    int Publish() {
        auto& e = execution_.evidence;
        auto old = Get(e, "previous_ref");
        e.RemoveMember("previous_ref");
        Set(e, "checkpoint_state", "published", e.GetAllocator());
        int rc = execution_.Save();
        return rc || old.empty() ? rc : store_.Retire(old);
    }
    int Restore(StreamAggregation& windows, const ResultSinkReport& report) {
        const auto& b = run_.binding;
        const auto& source = execution_.bindings["kafka_source"];
        const auto& sink = execution_.bindings["kafka_sink"];
        Json actual;
        if (!actual.Parse(report.binding_json.c_str()).IsObject() || !actual.HasMember("channel_revision") ||
            !actual.HasMember("connection_revision") || actual["channel_revision"] != sink["revision"] ||
            actual["connection_revision"] != sink["connection_revision"] ||
            b.channel_revision != source["revision"].GetUint64() ||
            b.connection_revision != source["connection_revision"].GetUint64() ||
            Hash(run_.plan.input->ToString(true)) != Get(execution_.bindings, "window_schema_hash"))
            return ESTALE;
        if (!execution_.Automatic()) return 0;
        auto& e = execution_.evidence;
        auto& a = e.GetAllocator();
        const auto& m = e["manifest"];
        std::string state;
        if (store_.Read(Canonical(m), Get(e, "checkpoint_ref"), &state) || Get(m, "job_id") != execution_.run.job_id ||
            m["revision"] != execution_.run.revision || Get(m, "bindings_hash") != bindings_hash_ ||
            Get(m, "source_cluster") != b.source_cluster || Get(m, "target_cluster") != b.target_cluster ||
            m["positions"] != WindowPositions(b.starts, a) || !windows.RestoreCheckpoint(state).ok())
            return ESTALE;
        generation_ = m["generation"].GetUint64();
        Set(e, "actual_starts", WindowPositions(b.starts, a), a);
        Set(e, "restored_generation", Value(generation_), a);
        return Publish();
    }
    Execution& execution_;
    StreamWindowExecution& run_;
    WindowCheckpointStore store_;
    const std::string bindings_hash_;
    uint64_t before_ = 0, generation_ = 0;
};
}  // namespace flowsql::scheduler::recovery
