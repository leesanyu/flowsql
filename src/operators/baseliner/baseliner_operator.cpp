// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "baseliner_operator.h"
#include <arrow/util/byte_size.h>
#include <framework/core/dataframe.h>
#include <framework/interfaces/iblock_transform_model_output.h>
#include <framework/interfaces/iblock_transform_result_output.h>
#include <framework/interfaces/ioperator_catalog.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <common/operator_component.hpp>
#include <common/operator_contract_observation.hpp>
#include <cstring>
#include <set>
#include "baseliner_data_contract.h"
#include "durable_store.h"
#include "model_output.h"
#include "operator_contract_package.h"
#include "poll_input.h"
#include "result_batch.h"
#include "result_codec.h"

namespace flowsql::baseliner {
namespace {
ConfigStatus ResolveCreation(const char* with, IQuerier* querier, ConfigSnapshot* result) {
    if (!with || std::strlen(with) > kMaxConfigBytes + 65536) return {ConfigError::kLimit, {}, "invalid config size"};
    rapidjson::Document doc;
    doc.Parse(with);
    if (!doc.IsObject()) return {ConfigError::kJson, {}, "invalid WITH object"};
    std::set<std::string> fields;
    for (auto it = doc.MemberBegin(); it != doc.MemberEnd(); ++it) {
        const std::string name(it->name.GetString(), it->name.GetStringLength());
        if (name != "config" && name != "parameters" && name != "model_output")
            return {ConfigError::kUnknown, {}, "unknown WITH field"};
        if (!fields.insert(name).second) return {ConfigError::kDuplicate, {}, "duplicate WITH field"};
    }
    if (doc.HasMember("parameters") == doc.HasMember("config"))
        return {ConfigError::kValue, {}, "exactly one config or parameters required"};
    auto* registry =
        querier ? static_cast<IConfigChannelRegistry*>(querier->First(IID_CONFIG_CHANNEL_REGISTRY)) : nullptr;
    ConfigSnapshot parsed;
    struct SnapshotRegistry final : IConfigChannelRegistry {
        ConfigChannelSnapshot snapshot;
        int Resolve(const char*, ConfigChannelSnapshot* out, std::string*) override {
            *out = snapshot;
            return 0;
        }
    } cached;
    if (doc.HasMember("parameters") && doc["parameters"].IsString()) {
        auto status = ParseConfig({doc["parameters"].GetString(), doc["parameters"].GetStringLength()}, &parsed);
        if (!status.ok()) return status;
    } else if (doc.HasMember("config") && doc["config"].IsString() && registry) {
        const std::string reference(doc["config"].GetString(), doc["config"].GetStringLength());
        const auto at = reference.rfind('@');
        uint64_t revision = 0;
        if (reference.compare(0, 7, "config.") != 0 || at == std::string::npos || at <= 7)
            return {ConfigError::kReference, {}, "exact config revision required"};
        const auto revision_text = reference.substr(at + 1);
        const auto converted =
            std::from_chars(revision_text.data(), revision_text.data() + revision_text.size(), revision);
        if (converted.ec != std::errc{} || converted.ptr != revision_text.data() + revision_text.size() ||
            revision == 0 || revision_text != std::to_string(revision))
            return {ConfigError::kReference, {}, "exact config revision required"};
        std::string error;
        if (registry->Resolve(reference.c_str(), &cached.snapshot, &error) != 0 || !cached.snapshot.content)
            return {ConfigError::kReference, {}, error};
        auto status = ParseConfig(*cached.snapshot.content, &parsed);
        if (!status.ok()) return status;
    } else
        return {ConfigError::kReference, {}, "config/parameters required"};
    return ResolveConfig(with, parsed.config.source, doc.HasMember("config") ? &cached : nullptr, result);
}
class BaselinerTask final : public IBlockTransformTask,
                            public IBlockTransformTimeDrivenTask,
                            public IBlockTransformInputSourceTask,
                            public IBlockTransformDatabaseInputTask,
                            public IBlockTransformDataFrameInputTask,
                            public IBlockTransformInputProgressTask,
                            public IBlockTransformManagedSinkTask,
                            public IBlockTransformModelOutputTask,
                            public IBlockTransformResultOutputTask,
                            public IOperatorConfigAdapter,
                            public IOperatorOutputObservation,
                            public IOperatorOutputPublication {
 public:
    BaselinerTask(ConfigSnapshot config, IQuerier* querier, std::string run)
        : config_(std::move(config)), querier_(querier), run_(std::move(run)) {}
    int ResolveInvocation(const char* request, std::string* result, DataSemanticsError* error) override {
        return ResolveContractInvocation(querier_, &config_, request, result, error);
    }
    void SetOutputPublicationObserver(std::function<int()> observer) override { observer_ = std::move(observer); }
    int OutputObservations(std::string* out) const override {
        if (!out) return EINVAL;
        dataset::Json observations(rapidjson::kArrayType);
        auto& a = observations.GetAllocator();
        for (const char* port : {"results", "model_parameters", "relation_fusion", "maintenance"}) {
            auto found = observed_.find(port);
            if (found != observed_.end())
                observations.PushBack(
                    contracts::ObservedOutput(port, found->second.first, run_ + "/" + port, found->second.second, a),
                    a);
            else if (std::string(port) == "results") {
                dataset::Value item(rapidjson::kObjectType);
                dataset::Set(item, "port_id", port, a);
                dataset::Set(item, "state", "not_observed", a);
                observations.PushBack(item, a);
            }
        }
        *out = dataset::Encode(observations);
        return 0;
    }
    ~BaselinerTask() override {
        auto input = std::atomic_load(&input_);
        if (input) input->Close();
        engine_.Close();
        store_.Close();
    }
    int BindResultOutput(const BlockResultOutputBinding& binding) override {
        if (binding.struct_size != sizeof(binding) || binding.contract_version != 1 || !binding.target || opened_ ||
            failed_ || cancelled_ || result_bound_ || managed_)
            return Fail("invalid result output binding");
        result_target_ = binding.target;
        if (result_target_ == config_.config.source ||
            (!config_.model_output.empty() && result_target_ == config_.model_output))
            return Fail("results overlap source/model target");
        if (binding.database) {
            const auto a = result_target_.find('.'), b = result_target_.find('.', a + 1);
            if (a == std::string::npos || b == std::string::npos ||
                result_target_.substr(0, a) != binding.database->Category() ||
                result_target_.substr(a + 1, b - a - 1) != binding.database->Name() ||
                config_.config.mode != Mode::kSnapshot)
                return Fail("specified result table requires snapshot and matching database lease");
            if (results_.Open(config_, binding.database, result_target_.substr(b + 1), SchemaKind::kResults) != 0)
                return Fail(results_.LastError());
            result_database_ = true;
            if (model_bound_ && !model_dataframe_ && results_.Join(models_) != 0) return Fail(results_.LastError());
        } else if (!result_target_.empty() && result_target_.compare(0, 10, "dataframe.") != 0)
            return Fail("result DataFrame target mismatch");
        result_bound_ = true;
        return 0;
    }
    int CompleteResultOutputPublication(bool published) override {
        if (!result_bound_ || result_database_ || result_state_ != "staged") return Fail("results were not staged");
        if (!published) {
            result_state_ = cancelled_ ? "cancelled" : "failed";
            return Fail("result DataFrame publication failed");
        }
        result_state_ = "committed";
        return cancelled_ ? Fail("results cancelled after publication") : 0;
    }
    std::string ModelOutputTarget() const override { return config_.model_output; }
    int BindModelOutput(const BlockModelOutputBinding& binding) override {
        if (binding.struct_size != sizeof(binding) || binding.contract_version != 1 || !binding.primary_target ||
            opened_ || failed_ || cancelled_ || model_bound_ || config_.model_output.empty() ||
            bool(binding.database) == bool(binding.dataframe))
            return Fail("invalid model output binding");
        const auto& target = config_.model_output;
        const std::string primary = binding.primary_target;
        if (target == primary || target == config_.config.source)
            return Fail("model output overlaps source/result target");
        const auto a = target.find('.'), b = target.find('.', a + 1);
        const auto category = target.substr(0, a), name = target.substr(a + 1, b - a - 1);
        const auto source_dot = config_.config.source.find('.', config_.config.source.find('.') + 1);
        const auto source_channel = config_.config.source.substr(0, source_dot);
        const auto target_channel = target.substr(0, b);
        const auto table = b == std::string::npos ? std::string{} : target.substr(b + 1);
        const std::set<std::string> reserved = {
            "baseline_tasks",   "baseline_model_versions",  "baseline_source_positions",
            "baseline_results", "baseline_relation_fusion", "baseline_maintenance"};
        if (primary == target_channel && reserved.count(table)) return Fail("model output overlaps managed relations");
        if (source_channel == target_channel)
            for (const auto& dataset : config_.config.datasets)
                if (dataset.table == table &&
                    (dataset.schema.empty() || (category == "sqlite" && dataset.schema == "main")))
                    return Fail("model output overlaps source relation");
        if (category == "dataframe") {
            if (!binding.dataframe || std::string(binding.dataframe->Category()) != category ||
                std::string(binding.dataframe->Name()) != name || !binding.dataframe->IsOpened())
                return Fail("model DataFrame binding mismatch");
            model_dataframe_ = binding.dataframe;
        } else {
            if (!binding.database || std::string(binding.database->Category()) != category ||
                std::string(binding.database->Name()) != name)
                return Fail("model database binding mismatch");
            if (models_.Open(config_, binding.database, table) != 0) return Fail(models_.LastError());
            if (source_channel == target_channel)
                for (const auto& dataset : config_.config.datasets)
                    if (dataset.table == table && (dataset.schema.empty() || dataset.schema == models_.DefaultSchema()))
                        return Fail("model output overlaps source relation");
        }
        model_bound_ = true;
        return 0;
    }
    int CompleteModelOutputPublication(bool published) override {
        if (!model_dataframe_ || model_state_ != "staged") return Fail("model DataFrame was not staged");
        if (!published) {
            model_state_ = cancelled_ ? "cancelled" : "failed";
            return Fail("model DataFrame publication failed");
        }
        model_state_ = "committed";
        return cancelled_ ? Fail("model cancelled after publication") : 0;
    }
    int BindInputSource(const char* source) override {
        if (opened_ || bound_ || !source || config_.config.source != source) return Fail("source binding mismatch");
        bound_ = true;
        return 0;
    }
    int BindManagedSink(const BlockTransformManagedSinkBinding& binding) override {
        if (opened_ || managed_ || result_bound_ || failed_ || cancelled_ || binding.struct_size != sizeof(binding) ||
            binding.contract_version != 1 || !binding.sink_channel || !binding.target || !binding.category ||
            !binding.name || (binding.relation && binding.relation[0]))
            return Fail("invalid baseliner managed target");
        auto* channel = dynamic_cast<IDatabaseChannel*>(binding.sink_channel);
        if (!channel || std::string(binding.target) != std::string(binding.category) + "." + binding.name ||
            std::string(channel->Category()) != binding.category || std::string(channel->Name()) != binding.name)
            return Fail("managed target binding mismatch");
        const std::set<std::string> reserved = {
            "baseline_tasks",   "baseline_model_versions",  "baseline_source_positions",
            "baseline_results", "baseline_relation_fusion", "baseline_maintenance"};
        for (const auto& dataset : config_.config.datasets)
            if (reserved.count(dataset.table)) return Fail("source overlaps managed baseline relations");
        if (model_bound_ && !model_dataframe_) {
            std::vector<Dataset> targets;
            for (const auto& table : reserved) {
                Dataset dataset;
                dataset.table = table;
                targets.push_back(std::move(dataset));
            }
            if (models_.ValidateRelations(channel, targets) != 0) return Fail(models_.LastError());
        }
        if (store_.Open(config_, channel, run_) != 0) return Fail(store_.LastError());
        if (store_.Load(&saved_) != 0) return Fail(store_.LastError());
        return LoadEnvelope();
    }
    int Inspect(std::shared_ptr<IDatabaseChannel> source, IDatabaseChannel* target, CheckpointRecovery* checkpoint) {
        if (config_.config.mode != Mode::kPoll || !config_.model_output.empty() ||
            config_.sha256_hex != checkpoint->config_hash || config_.config.task_key != checkpoint->task_key)
            return EINVAL;
        if (store_.Inspect(config_, target, checkpoint->run_id, &saved_, &checkpoint->lease_remaining_ms) != 0 ||
            saved_.generation < checkpoint->generation || LoadEnvelope())
            return EINVAL;
        checkpoint->generation = saved_.generation;
        // A live lease can still own the algorithm task. Recheck the entire checkpoint after it expires.
        if (checkpoint->lease_remaining_ms > 0) return 0;
        if (cursors_.empty()) return ESTALE;
        PollInput poll;
        if (poll.Initialize(config_, std::move(source), config_.config.source, progress_, cursors_)) return ESTALE;
        bound_ = true;
        std::shared_ptr<arrow::Schema> result;
        if (Open(MakeSchema(SchemaKind::kObservation), &result)) return EINVAL;
        return 0;
    }
    int LoadEnvelope() {
        progress_ = saved_.progress;
        if (saved_.generation > 0) {
            rapidjson::Document doc;
            doc.Parse<rapidjson::kParseFullPrecisionFlag>(saved_.checkpoint.data(), saved_.checkpoint.size());
            if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("version") || !doc["version"].IsUint() ||
                doc["version"].GetUint() != 1 || !doc.HasMember("engine") || !doc["engine"].IsString() ||
                !doc.HasMember("poll_cursors") || !doc["poll_cursors"].IsArray() || doc.MemberCount() != 3)
                return Fail("invalid task checkpoint envelope");
            for (const auto& item : doc["poll_cursors"].GetArray()) {
                if (!item.IsObject() || item.MemberCount() != 7) return Fail("invalid publication cursor");
                for (auto key : {"dataset", "binding", "epoch", "position"})
                    if (!item.HasMember(key) || !item[key].IsString() || !item[key].GetStringLength())
                        return Fail("missing publication cursor identity");
                for (auto key : {"next_bucket", "closed_before_bucket", "source_period_ns"})
                    if (!item.HasMember(key) || !item[key].IsInt64()) return Fail("invalid publication cursor range");
                auto text = [&](const char* key) {
                    return std::string(item[key].GetString(), item[key].GetStringLength());
                };
                PollCursor cursor{text("binding"),
                                  text("epoch"),
                                  text("position"),
                                  item["next_bucket"].GetInt64(),
                                  item["closed_before_bucket"].GetInt64(),
                                  item["source_period_ns"].GetInt64()};
                if (!cursors_.emplace(text("dataset"), std::move(cursor)).second)
                    return Fail("duplicate publication cursor");
            }
            saved_.checkpoint.assign(doc["engine"].GetString(), doc["engine"].GetStringLength());
        }
        managed_ = true;
        return 0;
    }
    std::string ManagedSinkResultJson() const override {
        rapidjson::StringBuffer b;
        rapidjson::Writer<rapidjson::StringBuffer> w(b);
        w.StartObject();
        auto text = [&](const char* key, const std::string& value) {
            w.Key(key);
            w.String(value.data(), value.size());
        };
        text("task_key", config_.config.task_key);
        text("run_id", run_);
        text("config_hash", config_.sha256_hex);
        w.Key("rows_written");
        w.Int64(result_bound_
                    ? (result_database_ ? results_.RowsWritten() : (result_state_ == "committed" ? result_rows_ : 0))
                    : rows_written_);
        w.Key("generation");
        w.Int64(store_.Generation());
        text("results_relation", result_bound_ ? result_target_ : "baseline_results");
        text("models_relation", result_bound_ ? config_.model_output : "baseline_model_versions");
        w.Key("source_positions");
        w.StartArray();
        for (const auto& p : durable_progress_.datasets) {
            w.StartObject();
            text("dataset_id", p.dataset_id);
            text("epoch", p.epoch);
            text("committed_position", p.committed_position);
            w.Key("closed_before_bucket");
            w.Int64(p.closed_before_bucket);
            w.EndObject();
        }
        w.EndArray();
        if (result_bound_ || !result_target_.empty()) {
            w.Key("results_output");
            w.StartObject();
            text("target", result_target_);
            auto state = result_database_ ? results_.State() : result_state_;
            if ((failed_ || cancelled_) && state != "committed" && state != "unknown")
                state = cancelled_ && result_state_ != "failed" ? "cancelled" : "failed";
            text("status", state);
            w.Key("rows_written");
            w.Int64(result_database_ ? results_.RowsWritten() : (result_state_ == "committed" ? result_rows_ : 0));
            w.EndObject();
        }
        if (!config_.model_output.empty()) {
            w.Key("model_output");
            w.StartObject();
            text("target", config_.model_output);
            auto state = model_dataframe_ ? model_state_ : models_.State();
            if ((failed_ || cancelled_) && state != "committed" && state != "unknown")
                state = cancelled_ && model_state_ != "failed" ? "cancelled" : "failed";
            text("status", state);
            w.Key("rows_written");
            w.Int64(model_dataframe_ ? (model_state_ == "committed" ? model_rows_ : 0) : models_.RowsWritten());
            w.EndObject();
        }
        if (!error_.empty()) text("error", error_);
        w.EndObject();
        return {b.GetString(), b.GetSize()};
    }
    int Open(std::shared_ptr<arrow::Schema> schema, std::shared_ptr<arrow::Schema>* output) override {
        if (output) output->reset();
        if (!output || opened_ || failed_ || cancelled_ || !bound_ ||
            (!config_.model_output.empty() && !model_bound_) || !schema ||
            !schema->Equals(*MakeSchema(SchemaKind::kObservation), true))
            return Fail("invalid baseliner Open/schema");
        auto* service = querier_ ? static_cast<IBaselineService*>(querier_->First(IID_BASELINE_SERVICE)) : nullptr;
        auto* control =
            querier_ ? static_cast<IBaselineStateControlService*>(querier_->First(IID_BASELINE_STATE_CONTROL_SERVICE))
                     : nullptr;
        auto* checkpoints =
            querier_ ? static_cast<IBaselineCheckpointService*>(querier_->First(IID_BASELINE_CHECKPOINT_SERVICE))
                     : nullptr;
        if ((managed_ || config_.config.state.idle_timeout_ms) && !checkpoints)
            return Fail("checkpoint service unavailable");
        if (engine_.Open(config_, service, control,
                         (managed_ || config_.config.state.idle_timeout_ms) ? checkpoints : nullptr) != 0)
            return Fail(engine_.LastError());
        engine_.SetTime(Now(), WallNow());
        if (engine_.SetSourceProgress(progress_) != 0) return Fail(engine_.LastError());
        if (managed_ && saved_.generation > 0 && engine_.RestoreCheckpoint(saved_.checkpoint) != 0)
            return Fail(engine_.LastError());
        saved_.checkpoint.clear();
        durable_progress_ = progress_;
        if (managed_) SetDeadlines(Now());
        opened_ = true;
        *output = MakeSchema(SchemaKind::kResults);
        return 0;
    }
    int ProcessBlock(const std::shared_ptr<arrow::RecordBatch>& input, int64_t timestamp,
                     std::vector<BlockTransformOutput>* outputs) override {
        if (!outputs || !outputs->empty() || !opened_ || failed_ || finished_ || cancelled_)
            return Fail("baseliner task unavailable");
        std::vector<Observation> observations;
        if (DecodeObservations(input, config_.config.read.max_pending_bytes, &observations, &error_) != 0)
            return Fail(error_);
        if (managed_ && saved_.generation > 0) {
            std::vector<Observation> fresh;
            for (auto& observation : observations) {
                int replay = engine_.ClassifyReplay(observation);
                if (replay < 0) return Fail(engine_.LastError());
                if (!replay) fresh.push_back(std::move(observation));
            }
            observations = std::move(fresh);
        }
        engine_.SetTime(Now(), WallNow());
        std::vector<BlockTransformOutput> staged;
        if (Maintain(timestamp, &staged) != 0) return -EINVAL;
        if (engine_.ValidateBatch(observations) != 0) return Fail(engine_.LastError());
        const auto budget = config_.config.read.max_pending_bytes;
        uint64_t retained = managed_ ? pending_bytes_ : result_bytes_;
        for (const auto& output : staged) retained += arrow::util::TotalBufferSize(*output.batch);
        if (retained > budget) return Fail("baseliner output budget exceeded");
        ResultBatchEncoder encoder(config_, budget - retained);
        std::vector<std::shared_ptr<arrow::RecordBatch>> batches;
        for (const auto& observation : observations) {
            if (cancelled_) return -ECANCELED;
            EvaluationOutput evaluated;
            if (engine_.Submit(observation, &evaluated) != 0) return Fail(engine_.LastError());
            for (const auto& row : evaluated.results)
                if (encoder.Append(row, &batches, &error_) != 0) return Fail(error_);
            for (const auto& row : evaluated.forecasts)
                if (encoder.Append(row, &batches, &error_) != 0) return Fail(error_);
            if (evaluated.relation && !result_bound_ &&
                encoder.AppendFusion(observation, *evaluated.relation, &batches, &error_) != 0)
                return Fail(error_);
        }
        if (encoder.Flush(&batches, &error_) != 0) return Fail(error_);
        std::vector<BlockTransformOutput> next;
        uint64_t bytes = 0;
        for (auto& batch : batches) {
            bytes += arrow::util::TotalBufferSize(*batch);
            next.push_back({std::move(batch), timestamp});
        }
        if (cancelled_) return -ECANCELED;
        if (managed_) {
            if (bytes > config_.config.read.max_pending_bytes - pending_bytes_)
                return Fail("unpublished results budget exceeded");
            for (auto& output : next) pending_.push_back(std::move(output.batch));
            pending_bytes_ += bytes;
            std::set<int64_t> buckets;
            for (const auto& observation : observations) buckets.insert(observation.bucket);
            pending_buckets_ += buckets.size();
            dirty_ = dirty_ || !observations.empty();
            if (Maintain(timestamp, &staged) != 0) return -EINVAL;
            if (pending_buckets_ >= config_.config.persistence.checkpoint_every_buckets && Publish() != 0)
                return -EINVAL;
        } else if (result_bound_) {
            if (bytes > config_.config.read.max_pending_bytes - result_bytes_)
                return Fail("specified result buffer budget exceeded");
            result_bytes_ += bytes;
            for (auto& output : next) {
                result_rows_ += output.batch->num_rows();
                if (result_database_)
                    result_batches_.push_back(std::move(output.batch));
                else
                    staged.push_back(std::move(output));
            }
        } else
            staged.insert(staged.end(), std::make_move_iterator(next.begin()), std::make_move_iterator(next.end()));
        for (const auto& item : staged) Capture(item.batch);
        *outputs = std::move(staged);
        return static_cast<int>(BlockTransformStatus::kContinue);
    }
    int Flush(std::vector<BlockTransformOutput>* outputs) override {
        if (!outputs || !outputs->empty() || !opened_ || failed_ || finished_ || cancelled_)
            return Fail("invalid baseliner Flush");
        if (engine_.Finish() != 0) return Fail(engine_.LastError());
        if (managed_) {
            dirty_ = true;
            if (Publish() != 0) return -EINVAL;
        }
        std::shared_ptr<arrow::RecordBatch> model_batch;
        if (!config_.model_output.empty()) {
            if (cancelled_) return -ECANCELED;
            std::vector<ModelParametersRow> rows;
            if (engine_.ExportModelParameters(&rows) != 0) return Fail(engine_.LastError());
            uint64_t retained = rows.capacity() * sizeof(ModelParametersRow);
            for (const auto& row : rows)
                retained += row.parameters.parameters_json.capacity() + row.parameters.maturity.capacity() +
                            row.identity.dataset_id.capacity() + row.identity.metric_id.capacity() +
                            row.identity.identity.capacity() + row.identity.source_epoch.capacity() +
                            row.model_basis_id.capacity();
            const auto budget = config_.config.read.max_pending_bytes - result_bytes_;
            if (retained >= budget) return Fail("final model buffer budget exceeded");
            if (EncodeModelParameters(config_, rows, budget - retained, &model_batch, &error_) != 0)
                return Fail(error_);
            rows.clear();
            rows.shrink_to_fit();
            if (cancelled_) return -ECANCELED;
            if (model_dataframe_) {
                DataFrame frame;
                frame.FromArrow(model_batch);
                if (model_dataframe_->Write(&frame) != 0) return Fail("model DataFrame staging failed");
                if (cancelled_) return -ECANCELED;
                model_rows_ = model_batch->num_rows();
                model_state_ = "staged";
            }
        }
        const bool joint = result_database_ && model_bound_ && !model_dataframe_ && results_.SharesSession(models_);
        if (result_database_) {
            if (results_.Write(result_batches_, joint ? &models_ : nullptr, joint ? model_batch : nullptr) != 0)
                return Fail(results_.LastError());
            for (const auto& batch : result_batches_) Capture(batch);
            result_batches_.clear();
        } else if (result_bound_) {
            if (!result_rows_) {
                std::shared_ptr<arrow::RecordBatch> empty;
                if (EncodeResults(config_, {}, config_.config.read.max_pending_bytes, &empty, &error_) != 0)
                    return Fail(error_);
                outputs->push_back({std::move(empty), 0});
            }
            result_state_ = "staged";
        }
        if (model_batch && !model_dataframe_ && !joint && models_.Write(model_batch) != 0)
            return Fail(models_.LastError());
        if (model_batch) Capture(model_batch);
        for (const auto& item : *outputs) Capture(item.batch);
        finished_ = true;
        return 0;
    }
    void Cancel() override {
        cancelled_ = true;
        auto input = std::atomic_load(&input_);
        if (input) input->Cancel();
        store_.Cancel();
        models_.Cancel();
        results_.Cancel();
    }
    std::string LastError() const override { return error_; }
    int GetTimeDriveState(BlockTransformTimeDriveState* state) override {
        if (!state) return EINVAL;
        *state = {kBlockTransformTimeDriveStateSize, kBlockTransformTimeDriveVersion, 0, {}, 0};
        if (opened_ && !failed_ && !finished_ && !cancelled_) {
            auto deadline = engine_.NextMaintenanceDeadline();
            if (managed_) {
                const auto persistence = dirty_ ? std::min(checkpoint_deadline_, renew_deadline_) : renew_deadline_;
                deadline = deadline ? std::min(*deadline, persistence) : persistence;
            }
            if (deadline) {
                state->armed = 1;
                state->deadline_ns = *deadline;
            }
        }
        return 0;
    }
    int OnTime(const BlockTransformTimeEvent& event, std::vector<BlockTransformOutput>* outputs) override {
        if (!outputs || !outputs->empty() || !opened_ || failed_ || finished_ || cancelled_ ||
            event.struct_size != sizeof(event) || event.contract_version != 1)
            return Fail("invalid checkpoint time event");
        engine_.SetTime(event.monotonic_now_ns, event.wall_now_ns);
        if (Maintain(event.wall_now_ns, outputs) != 0) return -EINVAL;
        if (managed_ && dirty_ && event.monotonic_now_ns >= checkpoint_deadline_) return Publish();
        if (managed_ && event.monotonic_now_ns >= renew_deadline_) {
            if (store_.Renew() != 0) return Fail(store_.LastError());
            renew_deadline_ = Now() + int64_t(config_.config.persistence.renew_ms) * 1000000;
        }
        return 0;
    }
    int CreateDatabaseInput(const BlockDatabaseInputBinding& binding, BlockDatabaseInput* output) override {
        if (!output) return EINVAL;
        *output = {};
        if (!ValidBlockDatabaseInputBinding(binding) || opened_ || failed_ || cancelled_ || !bound_ || input_ ||
            !config_.config.database_source || config_.config.source != binding.exact_source)
            return Fail("invalid database input binding");
        if (model_bound_ && !model_dataframe_ &&
            models_.ValidateRelations(binding.source.get(), config_.config.datasets) != 0)
            return Fail(models_.LastError());
        if (result_database_ && results_.ValidateRelations(binding.source.get(), config_.config.datasets) != 0)
            return Fail(results_.LastError());
        std::shared_ptr<IBlockStreamChannel> created;
        if (config_.config.mode == Mode::kSnapshot) {
            auto reader = std::make_shared<SnapshotInput>();
            std::atomic_store(&input_, std::static_pointer_cast<IBlockStreamChannel>(reader));
            if (cancelled_) reader->Cancel();
            auto snapshot = config_;
            if (managed_) snapshot.sha256_hex = RestoreCompatibilityHash(config_);
            if (reader->Initialize(std::move(snapshot), binding.source, binding.exact_source) != 0) {
                std::atomic_store(&input_, std::shared_ptr<IBlockStreamChannel>{});
                return Fail(reader->LastError());
            }
            created = std::move(reader);
        } else {
            if (saved_.generation > 0 && cursors_.empty()) return Fail("missing publication cursors");
            auto reader = std::make_shared<PollInput>();
            std::atomic_store(&input_, std::static_pointer_cast<IBlockStreamChannel>(reader));
            if (cancelled_) reader->Cancel();
            if (reader->Initialize(config_, binding.source, binding.exact_source, saved_.progress, cursors_) != 0) {
                std::atomic_store(&input_, std::shared_ptr<IBlockStreamChannel>{});
                return Fail(reader->LastError());
            }
            created = std::move(reader);
        }
        std::atomic_store(&input_, created);
        if (cancelled_) {
            created->Cancel();
            return -ECANCELED;
        }
        output->input = created.get();
        output->schema = MakeSchema(SchemaKind::kObservation);
        return 0;
    }
    int CreateDataFrameInput(const BlockDataFrameInputBinding& binding, BlockDataFrameInput* output) override {
        if (!output) return EINVAL;
        const bool valid_output =
            output->struct_size == sizeof(*output) && output->contract_version == kBlockDataFrameInputVersion;
        *output = {};
        if (!valid_output || !ValidBlockDataFrameInputBinding(binding) || opened_ || failed_ || cancelled_ || !bound_ ||
            input_ || !config_.config.dataframe_source || config_.config.source != binding.exact_source)
            return Fail("invalid DataFrame input binding");
        auto reader = std::make_shared<DataFrameSnapshotInput>();
        std::atomic_store(&input_, std::static_pointer_cast<IBlockStreamChannel>(reader));
        if (cancelled_) reader->Cancel();
        if (reader->InitializeDataFrame(config_, binding) != 0) {
            std::atomic_store(&input_, std::shared_ptr<IBlockStreamChannel>{});
            return Fail(reader->LastError());
        }
        const auto& fingerprint = reader->SourceFingerprint();
        const auto& dataset = config_.config.datasets.front();
        if (saved_.generation > 0 &&
            (progress_.datasets.size() != 1 || progress_.datasets.front().dataset_id != dataset.id ||
             progress_.datasets.front().epoch != fingerprint)) {
            std::atomic_store(&input_, std::shared_ptr<IBlockStreamChannel>{});
            return Fail("restored DataFrame snapshot fingerprint mismatch");
        }
        if (progress_.datasets.empty())
            progress_.datasets.push_back(
                {dataset.id, fingerprint, "snapshot:" + fingerprint, std::numeric_limits<int64_t>::min()});
        if (cancelled_) {
            reader->Cancel();
            return -ECANCELED;
        }
        output->input = reader.get();
        output->schema = reader->InputSchema();
        output->source_fingerprint = fingerprint;
        return 0;
    }
    void ReleaseDataFrameInput(IBlockStreamChannel* input) override { ReleaseDatabaseInput(input); }
    void ReleaseDatabaseInput(IBlockStreamChannel* input) override {
        auto owned = std::atomic_load(&input_);
        if (!owned || owned.get() != input) return;
        owned->Close();
        std::atomic_store(&input_, std::shared_ptr<IBlockStreamChannel>{});
    }
    int AcceptInputProgress(const BlockInputProgress& progress) override {
        if (!opened_ || failed_ || finished_ || cancelled_) return Fail("invalid progress lifecycle");
        std::vector<std::string> ids;
        for (const auto& d : config_.config.datasets) ids.push_back(d.id);
        if (!ValidateProgress(progress, ids).ok()) return Fail("invalid progress envelope");
        for (const auto& p : progress.datasets) {
            auto old = std::find_if(progress_.datasets.begin(), progress_.datasets.end(),
                                    [&](const auto& o) { return o.dataset_id == p.dataset_id; });
            if (old != progress_.datasets.end() &&
                (old->epoch != p.epoch || p.closed_before_bucket < old->closed_before_bucket))
                return Fail("regressing source progress");
        }
        bool changed = progress.datasets.size() != progress_.datasets.size();
        for (size_t i = 0; !changed && i < progress.datasets.size(); ++i) {
            auto& a = progress.datasets[i];
            auto& b = progress_.datasets[i];
            changed = a.dataset_id != b.dataset_id || a.epoch != b.epoch ||
                      a.committed_position != b.committed_position || a.closed_before_bucket != b.closed_before_bucket;
        }
        if (engine_.SetSourceProgress(progress) != 0) return Fail(engine_.LastError());
        progress_ = progress;
        if (managed_ && changed) {
            dirty_ = true;
            if (Publish() != 0) return -EINVAL;
        }
        return 0;
    }

 private:
    static int64_t Now() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    static int64_t WallNow() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    }
    int Maintain(int64_t timestamp, std::vector<BlockTransformOutput>* outputs) {
        if (!config_.config.state.idle_timeout_ms) return 0;
        std::vector<MaintenanceRow> rows;
        if (engine_.Maintain(&rows) != 0) return Fail(engine_.LastError());
        if (rows.empty()) return 0;
        std::shared_ptr<arrow::RecordBatch> batch;
        if (EncodeMaintenance(
                config_, rows,
                std::min(config_.config.read.max_pending_bytes, config_.config.state.maintenance_max_bytes), &batch,
                &error_) != 0)
            return Fail(error_);
        if (managed_) {
            auto bytes = uint64_t(arrow::util::TotalBufferSize(*batch));
            if (bytes > config_.config.read.max_pending_bytes - pending_bytes_)
                return Fail("maintenance unpublished byte budget exceeded");
            pending_bytes_ += bytes;
            pending_.push_back(std::move(batch));
            dirty_ = true;
            return Publish();
        }
        if (!result_bound_) outputs->push_back({std::move(batch), timestamp});
        return 0;
    }
    void SetDeadlines(int64_t now) {
        checkpoint_deadline_ = now + int64_t(config_.config.persistence.checkpoint_interval_ms) * 1000000;
        renew_deadline_ = now + int64_t(config_.config.persistence.renew_ms) * 1000000;
    }
    int Publish() {
        if (!dirty_) return 0;
        engine_.SetTime(Now(), WallNow());
        std::string checkpoint;
        if (engine_.ExportCheckpoint(&checkpoint) != 0) return Fail(engine_.LastError());
        if (cancelled_) return -ECANCELED;
        auto input = std::atomic_load(&input_);
        if (auto* poll = dynamic_cast<PollInput*>(input.get())) cursors_ = poll->Cursors();
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> w(buffer);
        w.StartObject();
        w.Key("version");
        w.Uint(1);
        w.Key("engine");
        w.String(checkpoint.data(), checkpoint.size());
        w.Key("poll_cursors");
        w.StartArray();
        for (const auto& [dataset, cursor] : cursors_) {
            w.StartObject();
            auto text = [&](const char* key, const std::string& value) {
                w.Key(key);
                w.String(value.data(), value.size());
            };
            text("dataset", dataset);
            text("binding", cursor.binding);
            text("epoch", cursor.epoch);
            text("position", cursor.position);
            w.Key("next_bucket");
            w.Int64(cursor.next_bucket);
            w.Key("closed_before_bucket");
            w.Int64(cursor.closed_before_bucket);
            w.Key("source_period_ns");
            w.Int64(cursor.source_period_ns);
            w.EndObject();
        }
        w.EndArray();
        w.EndObject();
        checkpoint.assign(buffer.GetString(), buffer.GetSize());
        if (checkpoint.size() > config_.config.persistence.max_checkpoint_bytes ||
            (config_.config.state.idle_timeout_ms && checkpoint.size() > config_.config.state.maintenance_max_bytes))
            return Fail("combined task checkpoint byte limit");
        if (store_.Publish(checkpoint, progress_, pending_) != 0) return Fail(store_.LastError());
        durable_progress_ = progress_;
        for (const auto& batch : pending_) {
            rows_written_ += batch->num_rows();
            Capture(batch);
        }
        pending_.clear();
        pending_bytes_ = pending_buckets_ = 0;
        dirty_ = false;
        SetDeadlines(Now());
        return observer_ ? observer_() : 0;
    }
    std::function<int()> observer_;
    void Capture(const std::shared_ptr<arrow::RecordBatch>& batch) {
        const auto schema = batch->schema();
        const char* port = schema->GetFieldIndex("parameters_json") >= 0 ? "model_parameters"
                           : schema->GetFieldIndex("event_kind") >= 0    ? "maintenance"
                           : schema->GetFieldIndex("fusion_score") >= 0  ? "relation_fusion"
                                                                         : "results";
        auto& observed = observed_[port];
        observed.first = schema;
        observed.second += batch->num_rows();
    }
    std::map<std::string, std::pair<std::shared_ptr<arrow::Schema>, int64_t>> observed_;
    int Fail(std::string error) {
        error_ = std::move(error);
        failed_ = true;
        if (result_bound_ && result_state_ != "committed") result_state_ = cancelled_ ? "cancelled" : "failed";
        if (!config_.model_output.empty() && model_state_ != "committed")
            model_state_ = cancelled_ ? "cancelled" : "failed";
        return -EINVAL;
    }
    ConfigSnapshot config_;
    IQuerier* querier_;
    EvaluationEngine engine_;
    DurableStore store_;
    ModelOutputStore models_, results_;
    std::string result_target_, result_state_ = "pending";
    std::vector<std::shared_ptr<arrow::RecordBatch>> result_batches_;
    uint64_t result_bytes_ = 0;
    int64_t result_rows_ = 0;
    bool result_bound_ = false, result_database_ = false;
    std::shared_ptr<IDataFrameChannel> model_dataframe_;
    std::string model_state_ = "pending";
    int64_t model_rows_ = 0;
    bool model_bound_ = false;
    StoredGeneration saved_;
    BlockInputProgress durable_progress_;
    std::vector<std::shared_ptr<arrow::RecordBatch>> pending_;
    PollCursors cursors_;
    std::string run_;
    uint64_t pending_bytes_ = 0, pending_buckets_ = 0;
    int64_t checkpoint_deadline_ = 0, renew_deadline_ = 0;
    int64_t rows_written_ = 0;
    bool managed_ = false, dirty_ = false;
    std::shared_ptr<IBlockStreamChannel> input_;
    BlockInputProgress progress_;
    std::atomic<bool> cancelled_{false};
    bool bound_ = false, opened_ = false, failed_ = false, finished_ = false;
    std::string error_;
};
}  // namespace
int BaselinerOperator::Load(IQuerier* querier) {
    if (!querier) return EINVAL;
    querier_ = querier;
    return 0;
}
int BaselinerOperator::Start() {
    if (!querier_) return EINVAL;
    static const char component_anchor = 0;
    DataSemanticsError contract_error;
    // Direct-plugin and BinAddon paths share this immutable component declaration.
    // BinAddon performs the final association publication after activation.
    contract_identity_ = {"explore", "baseliner", contracts::ComponentDigest(&component_anchor), "", "", "unavailable"};
    auto* catalog = static_cast<IOperatorContractCatalog*>(querier_->First(IID_OPERATOR_CONTRACT_CATALOG));
    if (catalog) {
        std::vector<PreparedOperatorContract> prepared;
        OperatorComponentContract previous;
        if (catalog->Lookup("explore", "baseliner", &previous, &contract_error) == 0 &&
            catalog->Prepare({{"explore", "baseliner", contract_identity_.component_revision,
                               contracts::kBaselinerContract, previous.component_revision}},
                             &prepared, &contract_error) == 0)
            if (host_managed_contract_ || catalog->Commit(prepared, &contract_error) == 0)
                contract_identity_ = prepared.front().association;
    }
    if (!host_managed_contract_) {
        auto* directory = static_cast<IOperatorCatalog*>(querier_->First(IID_OPERATOR_CATALOG));
        if (directory) directory->UpsertBatch({{"explore", "baseliner", "cpp", "component", Description(), "data"}});
    }
    started_ = true;
    return 0;
}
int BaselinerOperator::Stop() {
    started_ = false;
    return 0;
}
int BaselinerOperator::Unload() {
    querier_ = nullptr;
    return 0;
}
int BaselinerOperator::CreateTask(const BlockTransformTaskConfig& config, IBlockTransformTask** task) {
    if (!task) return EINVAL;
    *task = nullptr;
    if (!started_ || config.struct_size != kBlockTransformTaskConfigSize ||
        config.contract_version != kBlockTransformContractVersion || !config.task_id || !config.task_id[0])
        return EINVAL;
    if (config.pushed_filter_plan_json && config.pushed_filter_plan_json[0] &&
        std::strcmp(config.pushed_filter_plan_json, "{\"version\":1,\"root\":null}") != 0)
        return EINVAL;
    ConfigSnapshot parsed;
    if (!ResolveCreation(config.with_params_json, querier_, &parsed).ok()) return EINVAL;
    *task = new BaselinerTask(std::move(parsed), querier_,
                              std::string(config.task_id) + ":" +
                                  std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    return 0;
}
int BaselinerOperator::InspectCheckpoint(const char* with, const char* exact_source,
                                         std::shared_ptr<IDatabaseChannel> source, IDatabaseChannel* target,
                                         CheckpointRecovery* checkpoint) {
    auto* registry = static_cast<IConfigChannelRegistry*>(querier_->First(IID_CONFIG_CHANNEL_REGISTRY));
    ConfigSnapshot config;
    if (!ResolveConfig(with, exact_source, registry, &config).ok()) return EINVAL;
    return BaselinerTask(std::move(config), querier_, checkpoint->run_id)
        .Inspect(std::move(source), target, checkpoint);
}
void BaselinerOperator::ReleaseTask(IBlockTransformTask* task) { delete task; }
int BaselinerOperator::ResolveInvocation(const char* request, std::string* result, DataSemanticsError* error) {
    return ResolveContractInvocation(querier_, nullptr, request, result, error);
}
int BaselinerOperator::NormalizeSourceConfig(const char* with, const char* source, std::string* output,
                                             std::string* error) const {
    if (!with || !source || !output) return EINVAL;
    ConfigSnapshot config;
    auto* registry =
        querier_ ? static_cast<IConfigChannelRegistry*>(querier_->First(IID_CONFIG_CHANNEL_REGISTRY)) : nullptr;
    auto status = ResolveConfig(with, source, registry, &config);
    if (!status.ok()) {
        if (error) *error = status.path + ": " + status.message;
        return EINVAL;
    }
    if (!config.exact_reference.empty()) {
        *output = with;
    } else {
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("parameters");
        writer.String(config.original_json.data(), config.original_json.size());
        if (!config.model_output.empty()) {
            writer.Key("model_output");
            writer.String(config.model_output.data(), config.model_output.size());
        }
        writer.EndObject();
        output->assign(buffer.GetString(), buffer.GetSize());
    }
    if (error) error->clear();
    return 0;
}
int BaselinerOperator::DescribeExecution(const BlockTransformExecutionRequest& request,
                                         BlockTransformExecutionPolicy* output) const {
    const auto* source = request.exact_source;
    const auto* with = request.with_params_json;
    if (!output || !source) return EINVAL;
    *output = {};
    ConfigSnapshot config;
    auto* registry =
        querier_ ? static_cast<IConfigChannelRegistry*>(querier_->First(IID_CONFIG_CHANNEL_REGISTRY)) : nullptr;
    if (!ResolveConfig(with ? with : "", source, registry, &config).ok()) return EINVAL;
    output->continuous = config.config.mode == Mode::kPoll;
    output->requires_async = output->continuous;
    return 0;
}
}  // namespace flowsql::baseliner
