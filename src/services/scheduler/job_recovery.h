// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <arrow/api.h>
#include <framework/core/sql_aggregation.h>
#include <framework/core/sql_parser.h>
#include <framework/interfaces/iblock_stream_manager.h>
#include <framework/interfaces/ichannel_registry.h>
#include <framework/interfaces/icheckpoint_recovery.h>
#include <framework/interfaces/idatabase_factory.h>
#include <framework/interfaces/ijob_recovery.h>
#include <framework/interfaces/ikafka_connection_service.h>
#include <framework/interfaces/ikafka_recovery.h>
#include <framework/interfaces/iresult_sink.h>
#include <common/channel_dataset.hpp>
#include <common/iquerier.hpp>
#include <map>
#include "scheduler_batch_runtime.h"
#include "scheduler_internal_utils.h"

namespace flowsql::scheduler::recovery {
using namespace dataset;

inline void DescribeBindings(IQuerier* q, const SqlStatement& stmt, Json& bindings) {
    auto& a = bindings.GetAllocator();
    const auto& source = stmt.sources.front();
    if (auto* catalog = static_cast<IKafkaChannelCatalog*>(q->First(IID_KAFKA_CHANNEL_CATALOG))) {
        auto describe = [&](const std::string& ref, const char* key) {
            KafkaChannelDescription channel;
            if (ref.rfind("kafka.", 0) || catalog->DescribeChannel(ref.c_str() + 6, &channel)) return;
            Value snapshot(rapidjson::kObjectType);
            Set(snapshot, "topic", channel.topic, a);
            Set(snapshot, "group", channel.consumer_group, a);
            Set(snapshot, "payload", channel.payload_kind, a);
            Set(snapshot, "commit_policy", channel.commit_policy, a);
            snapshot.AddMember("revision", channel.revision, a)
                .AddMember("connection_revision", channel.connection_revision, a);
            bindings.AddMember(Value(key, a), snapshot, a);
        };
        describe(source, "kafka_source");
        describe(stmt.dest, "kafka_sink");
    }
    if (source.rfind("netadapter.", 0) == 0) {
        q->Traverse(IID_BLOCK_STREAM_MANAGER, [&](void* raw) {
            static_cast<IBlockStreamManager*>(raw)->QueryChannels(
                [&](const auto& type, const auto& name, const auto& options, const auto&) {
                    if (type + "." + name != source) return;
                    Json config;
                    config.Parse(options.c_str());
                    config.RemoveMember("readers");
                    Set(bindings, "capture_config", Hash(Canonical(config)), a);
                });
            return 0;
        });
    }
    if (auto* db = static_cast<IDatabaseFactory*>(q->First(IID_DATABASE_FACTORY))) {
        db->List([&](const char* type, const char* name, const char* config) {
            const auto reference = std::string(type) + "." + name;
            if (reference != source && reference != stmt.dest) return;
            Json parsed;
            parsed.Parse(config);
            if (!parsed.IsObject()) return;
            if (reference == source) Set(bindings, "input_database", Hash(Canonical(parsed)), a);
            if (reference == stmt.dest) Set(bindings, "output_database", Hash(Canonical(parsed)), a);
        });
    }
    if (stmt.aggregation && stmt.aggregation->streaming) bindings.AddMember("active_window", true, a);
}

inline std::vector<KafkaOffset> Positions(const Value& evidence) {
    std::vector<KafkaOffset> result;
    if (!evidence.HasMember("positions") || !evidence["positions"].IsArray()) return result;
    for (const auto& p : evidence["positions"].GetArray()) {
        if (!p.IsObject() || !p.HasMember("partition") || !p["partition"].IsInt() || !p.HasMember("next_offset") ||
            !p["next_offset"].IsInt64())
            return {};
        result.push_back({p["partition"].GetInt(), p["next_offset"].GetInt64()});
    }
    return result;
}
inline std::string KafkaPlan(IQuerier* q, const Value& prior, const Value& bindings, Json* plan) {
    const auto& source = bindings["kafka_source"];
    if (Get(source, "payload") != "structured" || Get(source, "commit_policy") != "after_success")
        return "原始包代次或本次消费提交无法核实";
    if (!bindings.HasMember("kafka_sink") || !bindings["operators"].Empty() ||
        Get(bindings["kafka_sink"], "payload") != "structured")
        return "无法核实算子状态或出口交付";
    const auto positions = Positions(prior);
    if (Get(prior, "output") != "confirmed" || positions.empty() || Get(prior, "publication_id").empty())
        return "交付或位点提交未确认，重放可能重复";
    auto* service = static_cast<IKafkaConnectionService*>(q->First(IID_KAFKA_CONNECTION_SERVICE));
    IKafkaClientSession* session = nullptr;
    std::string reason;
    if (!service || service->OpenSession(bindings["sources"][0].GetString() + 6, "source", &session, &reason))
        return "消费连接不可用";
    const auto release = [service](IKafkaClientSession* p) { service->ReleaseSession(p); };
    std::unique_ptr<IKafkaClientSession, decltype(release)> owner(session, release);
    auto* verifier = dynamic_cast<IKafkaRecoverySession*>(session);
    const auto& snapshot = session->Snapshot();
    if (!verifier || snapshot.channel_revision != source["revision"].GetUint64() ||
        snapshot.connection_revision != source["connection_revision"].GetUint64() ||
        verifier->VerifyCommitted(positions))
        return "分区或消费组有效位点与已确认输出不一致，可能缺失或重复";
    auto& a = plan->GetAllocator();
    Set(*plan, "method", "kafka_offsets", a);
    Set(*plan, "output", "pending", a);
    Set(*plan, "reason", "按消费组已提交位置续读，跨系统交付仍存在重复风险", a);
    plan->AddMember("duplicate_risk", true, a).AddMember("positions", Copy(prior["positions"], a), a);
    Set(*plan, "publication_id", Get(prior, "publication_id"), a);
    return {};
}
inline std::string CheckpointPlan(IQuerier* q, ICheckpointRecovery* provider, const SqlStatement& stmt,
                                  const Value& prior, Json* plan) {
    auto* db = static_cast<IDatabaseChannelLeaseProvider*>(q->First(IID_DATABASE_CHANNEL_LEASE_PROVIDER));
    if (!db || !provider || Get(prior, "run_id").empty() || Get(prior, "task_key").empty() ||
        Get(prior, "config_hash").empty() || !prior.HasMember("generation") || !prior["generation"].IsInt64())
        return "缺少可核实的托管检查点身份";
    auto channel = [db](const std::string& reference) {
        auto dot = reference.find('.');
        return db->AcquireChannel(reference.substr(0, dot).c_str(), reference.substr(dot + 1).c_str());
    };
    auto source = channel(stmt.sources.front()), target = channel(stmt.dest);
    Json with(rapidjson::kObjectType);
    for (const auto& [key, value] : stmt.operator_with_params.front())
        Set(with, key.c_str(), value, with.GetAllocator());
    CheckpointRecovery checkpoint{Get(prior, "run_id"), Get(prior, "task_key"), Get(prior, "config_hash"),
                                  prior["generation"].GetInt64()};
    if (!source || !target ||
        provider->InspectCheckpoint(Encode(with).c_str(), stmt.sources.front().c_str(), source, target.get(),
                                    &checkpoint) != 0 ||
        checkpoint.generation <= 0)
        return "检查点缺失，或配置、写入归属、来源进度不相容，禁止冷启动";
    auto& a = plan->GetAllocator();
    Set(*plan, "method", "checkpoint", a);
    Set(*plan, "task_key", checkpoint.task_key, a);
    Set(*plan, "config_hash", checkpoint.config_hash, a);
    Set(*plan, "reason", "按托管检查点与联合发布的来源进度续算", a);
    Set(*plan, "output", "pending", a);
    plan->AddMember("expected_generation", checkpoint.generation, a);
    if (checkpoint.lease_remaining_ms > 0) plan->AddMember("lease_remaining_ms", checkpoint.lease_remaining_ms, a);
    return {};
}
template <class Inspect>
inline std::string Plan(IQuerier* q, const Value& previous, const Value& bindings, Json* plan, Inspect inspect) {
    if (!previous.IsObject() || !previous.HasMember("bindings") || previous["bindings"] != bindings ||
        !previous.HasMember("evidence") || !previous["evidence"].IsObject())
        return "来源、算子或出口绑定已变化";
    const auto& prior = previous["evidence"];
    const auto& sources = bindings["sources"];
    const auto& ops = bindings["operators"];
    const auto sink = Get(bindings, "sink");
    if (sources.Size() != 1) return "无法核实多来源进度";
    if (bindings.HasMember("capture_config") && Get(prior, "input") == "not_started" &&
        Get(prior, "output") == "none" && Get(prior, "failure") == "source_unavailable") {
        auto& a = plan->GetAllocator();
        if (Get(prior, "method") == "live_capture") {
            plan->CopyFrom(prior, a);
            plan->RemoveMember("input");
            plan->RemoveMember("failure");
        } else {
            Set(*plan, "method", "initial_start", a);
            Set(*plan, "reason", "来源打开失败，尚未读取输入或写入输出，按原条件重新启动", a);
        }
        Set(*plan, "output", "pending", a);
        return {};
    }
    if (bindings.HasMember("active_window")) return "位点可能已提交，内存中的活动窗口已丢失，重放可能重复";
    if (bindings.HasMember("kafka_source")) return KafkaPlan(q, prior, bindings, plan);
    if (ops.Size() == 1 && bindings.HasMember("input_database") && bindings.HasMember("output_database"))
        return inspect(prior);
    const bool npm = ops.Size() == 1 && Get(ops[0], "category") == "npm" && Get(ops[0], "name") == "basic";
    if (npm && (Get(prior, "metadata_status") != "known" || Get(prior, "output") != "isolated_run"))
        return "上次 NPM 输出状态未知，请先核对写入结果";
    if (npm && Get(prior, "run_status") != "writing") return "无法确认上次 NPM 在写入中被中断，请先核对算子终态和输出";
    if (bindings.HasMember("capture_config") &&
        ((ops.Empty() && IsDataframeRefName(sink)) ||
         (npm && bindings.HasMember("output_database") && !Get(prior, "run_id").empty()))) {
        if (!npm) {
            auto* registry = static_cast<IChannelRegistry*>(q->First(IID_CHANNEL_REGISTRY));
            if (!registry || registry->Get(DataframeNamePart(sink).c_str())) return "已有同名输出，无法安全新开运行";
        }
        auto& a = plan->GetAllocator();
        Set(*plan, "method", "live_capture", a);
        Set(*plan, "output", npm ? "isolated_run" : "new_dataframe", a);
        Set(*plan, "reason", npm ? "重新采集，新建空会话，旧结果仍归原运行" : "从当前时刻采集，停机期间的报文无法补回",
            a);
        if (npm) Set(*plan, "previous_run_id", Get(prior, "run_id"), a);
        plan->AddMember("gap", true, a)
            .AddMember("gap_from_ms",
                       prior.HasMember("source_progress_ns") && prior["source_progress_ns"].IsInt64()
                           ? Value(prior["source_progress_ns"].GetInt64() / 1000000)
                           : Value(),
                       a)
            .AddMember("gap_to_ms", Value(), a)
            .AddMember("duplicate_risk", false, a);
        return {};
    }
    return "缺少可验证的来源进度、计算状态或独立出口，可能缺失或重复";
}

class Execution {
 public:
    explicit Execution(IQuerier* q) : id(SchedulerBatchRuntime::CurrentExecutionId()) {
        if (id.empty() || !q) return;
        store = static_cast<IJobRecovery*>(q->First(IID_JOB_RECOVERY));
        if (!store) return;
        status = store->GetExecution(id, &run);
        if (status == 0) {
            evidence.Parse(run.evidence.c_str());
            bindings.Parse(run.bindings.c_str());
        }
    }
    bool Durable() const { return status == 0; }
    bool Automatic() const { return Durable() && run.trigger != "manual"; }
    int Save() const { return store->RecordEvidence(id, Encode(evidence)); }
    bool Kafka() const {
        return Durable() && bindings.HasMember("kafka_source") && bindings.HasMember("kafka_sink") &&
               bindings["operators"].Empty() && !bindings.HasMember("active_window") &&
               Get(bindings["kafka_source"], "commit_policy") == "after_success";
    }
    int ResumeKafka(IBlockStreamChannel* block) {
        if (!Automatic() || Get(evidence, "method") != "kafka_offsets") return 0;
        auto* reader = dynamic_cast<IKafkaRecoverySource*>(block);
        if (!reader || reader->Resume(Positions(evidence))) return ESTALE;
        auto& a = evidence.GetAllocator();
        Set(evidence, "actual_starts", Copy(evidence["positions"], a), a);
        Set(evidence, "output", "confirmed", a);
        return Save();
    }
    int BeforeDelivery() {
        if (!Kafka()) return 0;
        Set(evidence, "output", "unknown", evidence.GetAllocator());
        return Save();
    }
    int ConfirmDelivery(const arrow::RecordBatch& batch, const ResultSinkReport& report) {
        if (report.unknown_rows || report.not_sent_rows || report.confirmed_rows != report.input_rows) return EIO;
        std::map<int32_t, int64_t> offsets;
        for (const auto& p : Positions(evidence)) offsets[p.partition] = p.next_offset;
        auto partitions = std::static_pointer_cast<arrow::Int32Array>(batch.GetColumnByName("__kafka_partition"));
        auto positions = std::static_pointer_cast<arrow::Int64Array>(batch.GetColumnByName("__kafka_offset"));
        for (int64_t i = 0; i < batch.num_rows(); ++i) offsets[partitions->Value(i)] = positions->Value(i) + 1;
        Json next;
        next.CopyFrom(evidence, next.GetAllocator());
        auto& a = next.GetAllocator();
        Value recorded(rapidjson::kArrayType);
        for (const auto& [partition, offset] : offsets) {
            Value p(rapidjson::kObjectType);
            p.AddMember("partition", partition, a).AddMember("next_offset", offset, a);
            recorded.PushBack(p, a);
        }
        Set(next, "positions", std::move(recorded), a);
        Set(next, "output", "confirmed", a);
        Set(next, "publication_id", report.publication_id, a);
        Set(next, "confirmed_rows", Value(report.confirmed_rows), a);
        evidence.Swap(next);
        return Save();
    }
    bool TemporaryOpenFailure(int rc) {
        if (!Durable() || !bindings.HasMember("capture_config")) return false;
        if (rc != EAGAIN && rc != ENETDOWN && rc != ENETUNREACH && rc != EHOSTUNREACH && rc != ECONNREFUSED &&
            rc != ETIMEDOUT)
            return false;
        auto& a = evidence.GetAllocator();
        Set(evidence, "failure", "source_unavailable", a);
        Set(evidence, "input", "not_started", a);
        Set(evidence, "output", "none", a);
        return Save() == 0;
    }
    int CaptureOpened() {
        if (!Durable() || !bindings.HasMember("capture_config")) return 0;
        auto& a = evidence.GetAllocator();
        auto start = CurrentTimeMs();
        Set(evidence, "capture_start_ms", Value(start), a);
        if (!evidence.HasMember("output")) Set(evidence, "output", "unknown", a);
        if (evidence.HasMember("gap")) Set(evidence, "gap_to_ms", Value(start), a);
        return Save();
    }
    bool MatchesCheckpoint(const std::string& text) const {
        Json current;
        current.Parse(text.c_str());
        return current.IsObject() && current.HasMember("generation") &&
               current["generation"] == evidence["expected_generation"] &&
               Get(current, "task_key") == Get(evidence, "task_key") &&
               Get(current, "config_hash") == Get(evidence, "config_hash");
    }
    int Managed(const std::string& text) {
        if (!Durable() || text.empty()) return 0;
        Json result;
        result.Parse(text.c_str());
        if (!result.IsObject() || Get(result, "run_id").empty()) return 0;
        Json next;
        next.CopyFrom(evidence, next.GetAllocator());
        auto& a = next.GetAllocator();
        for (const auto* key : {"run_id", "run_status", "metadata_status", "rows_written", "task_key", "config_hash",
                                "generation", "source_positions"})
            if (result.HasMember(key)) Set(next, key, Copy(result[key], a), a);
        if (result.HasMember("generation")) {
            if (Get(next, "method") == "checkpoint" && !next.HasMember("restored_generation")) {
                if (!MatchesCheckpoint(text)) return ESTALE;
                Set(next, "restored_generation", Copy(result["generation"], a), a);
                Set(next, "restored_positions", Copy(result["source_positions"], a), a);
            }
            Set(next, "output", result["generation"].GetInt64() > 0 ? "checkpoint_committed" : "pending", a);
        }
        if (result.HasMember("diagnostics")) {
            const auto& diag = result["diagnostics"];
            if (diag.HasMember("common_candidate_ns") && diag["common_candidate_ns"].IsInt64())
                Set(next, "source_progress_ns", Copy(diag["common_candidate_ns"], a), a);
        }
        if (result.HasMember("run_status")) Set(next, "output", "isolated_run", a);
        if (next == evidence) return 0;
        evidence.Swap(next);
        return Save();
    }
    int status = error::NOT_FOUND;
    JobExecution run;
    Json evidence, bindings;

 private:
    std::string id;
    IJobRecovery* store = nullptr;
};
}  // namespace flowsql::scheduler::recovery
