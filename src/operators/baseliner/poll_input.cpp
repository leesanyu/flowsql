// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "poll_input.h"
#include <algorithm>
#include <cerrno>

namespace flowsql::baseliner {
namespace {
PublishedProjection Projection(const Dataset& d) {
    PublishedProjection result;
    result.time_column = d.bucket_column;
    result.time_unit_ns = d.unit == TimeUnit::kBucketId ? 0
                          : d.unit == TimeUnit::kNs     ? 1
                          : d.unit == TimeUnit::kUs     ? 1000
                          : d.unit == TimeUnit::kMs     ? 1000000
                                                        : 1000000000;
    result.identity = d.deduplicate_keys;
    auto add = [&](const Expression& expr) {
        if (expr.aggregate != Aggregate::kCount && !expr.column.empty()) result.measures.push_back(expr.column);
    };
    for (const auto& metric : d.metrics) {
        add(metric.value);
        add(metric.numerator);
        add(metric.denominator);
        if (metric.sample_count) add(*metric.sample_count);
        for (const auto& child : metric.relation_metrics) add(child.value);
    }
    return result;
}
void ApplyProof(const PublishedDatasetProgress& proof, Dataset& d) {
    d.schema = proof.schema;
    for (const auto& field : proof.required->fields()) {
        const auto types = {LogicalType::kBoolean, LogicalType::kInt64, LogicalType::kUInt64, LogicalType::kFloat64,
                            LogicalType::kUtf8};
        auto type =
            std::find_if(types.begin(), types.end(), [&](auto t) { return field->type()->Equals(ArrowType(t)); });
        if (type == types.end() || field->name().empty()) throw std::runtime_error("unsupported publication column");
        if (d.fields.emplace(field->name(), *type).first->second != *type)
            throw std::runtime_error("publication field type mismatch: " + field->name());
    }
    for (const auto& filter : proof.constraints) {
        if (!d.fields.count(filter.column) || static_cast<size_t>(d.fields.at(filter.column)) != filter.value.index())
            throw std::runtime_error("publication constraint type mismatch: " + filter.column);
        d.filter.push_back({filter.column, filter.op, filter.value});
    }
}
int64_t SelectedEnd(const Dataset& d, int64_t closed) { return std::min(closed, d.scope.end_bucket.value_or(closed)); }
bool SameSelection(const PublishedDatasetProgress& a, const PublishedDatasetProgress& b) {
    return a.required->Equals(*b.required) &&
           std::equal(
               a.constraints.begin(), a.constraints.end(), b.constraints.begin(), b.constraints.end(),
               [](const auto& l, const auto& r) { return l.column == r.column && l.op == r.op && l.value == r.value; });
}
}  // namespace

int PollInput::Initialize(ConfigSnapshot config, std::shared_ptr<IDatabaseChannel> source,
                          std::string_view exact_source, const BlockInputProgress& restore,
                          const PollCursors& cursors) {
    if (opened_ || source_ || cancelled_ || !source || config.config.mode != Mode::kPoll ||
        !config.config.database_source || config.config.source != exact_source ||
        !MatchesDatabaseSource(config.config, source.get())) {
        error_ = "invalid poll source";
        return -1;
    }
    std::vector<std::string> ids;
    for (const auto& d : config.config.datasets) ids.push_back(d.id);
    if (ids.empty() || !ValidateProgress(restore, ids).ok() ||
        ((!cursors.empty() || !restore.datasets.empty()) && cursors.size() != ids.size())) {
        error_ = "invalid poll restore envelope";
        return -1;
    }
    auto* capability = dynamic_cast<IDatabasePublishedSource*>(source.get());
    if (!capability) {
        error_ = "source lacks published progress capability";
        return -1;
    }
    DatabaseSnapshotOptions options;
    options.operation_timeout_ms = config.config.persistence.operation_timeout_ms;
    std::shared_ptr<IDatabasePublishedProgressReader> reader;
    if (capability->CreatePublishedProgressReader(options, &reader) != 0 || !reader) {
        error_ = "cannot create published progress reader";
        return -1;
    }
    config_ = std::move(config);
    source_ = std::move(source);
    std::atomic_store(&progress_, reader);
    if (cancelled_) {
        reader->Cancel();
        error_ = "poll input cancelled during initialization";
        return -1;
    }
    try {
        const int64_t width = BucketWidth(config_.config, TimeUnit::kNs);
        for (size_t i = 0; i < config_.config.datasets.size(); ++i) {
            const auto& d = config_.config.datasets[i];
            DatasetState state;
            state.request = {d.id, d.schema, d.table, d.scope.producer_scope, width, d.scope.contract, Projection(d)};
            PublishedDatasetProgress latest;
            if (progress_->ReadProgress(state.request, "", &latest) != 0) {
                error_ = progress_->LastError();
                return -1;
            }
            if (!ValidateProgress({1, {latest.progress}}, {d.id}).ok() ||
                latest.progress.closed_before_bucket < latest.first_bucket || !latest.required || !latest.verify ||
                !latest.session || latest.binding.empty()) {
                error_ = "invalid source publication contract";
                return -1;
            }
            auto reject = [&](const std::string& detail) {
                error_ = d.id + ": " + detail;
                return -1;
            };
            const auto& head = latest.progress;
            const auto begin = d.scope.begin_bucket.value_or(latest.first_bucket);
            state.cursor = {
                latest.binding,         head.epoch, head.committed_position, begin, head.closed_before_bucket,
                latest.source_period_ns};
            if (!cursors.empty()) {
                const auto it = cursors.find(d.id);
                if (it == cursors.end()) return reject("missing publication binding");
                const auto& saved = it->second;
                if (saved.binding != latest.binding)
                    return reject("publication source, relation, contract, adapter, scope or bucket width changed");
                if (saved.epoch != head.epoch) return reject("publication epoch changed");
                if (saved.next_bucket < latest.first_bucket) return reject("publication retention gap");
                if (saved.next_bucket < begin || head.closed_before_bucket < saved.closed_before_bucket ||
                    saved.source_period_ns != latest.source_period_ns)
                    return reject("publication prefix regressed or period changed");
                auto verify = [&](const std::string& position, int64_t closed, bool confirmed) {
                    PublishedDatasetProgress record;
                    if (progress_->ReadProgress(state.request, position, &record))
                        return reject(progress_->LastError());
                    const auto& p = record.progress;
                    if (record.binding != saved.binding || p.epoch != saved.epoch || p.committed_position != position ||
                        record.source_period_ns != saved.source_period_ns || record.first_bucket > saved.next_bucket ||
                        p.closed_before_bucket > head.closed_before_bucket ||
                        (confirmed ? SelectedEnd(d, p.closed_before_bucket) : p.closed_before_bucket) != closed)
                        return reject("saved publication position no longer covers requested range");
                    return 0;
                };
                if (verify(saved.position, saved.closed_before_bucket, false)) return -1;
                auto old = std::find_if(restore.datasets.begin(), restore.datasets.end(),
                                        [&](const auto& p) { return p.dataset_id == d.id; });
                if (old != restore.datasets.end()) {
                    if (old->epoch != saved.epoch || saved.next_bucket != std::max(begin, old->closed_before_bucket))
                        return reject("confirmed epoch or consumption boundary changed");
                    if (old->committed_position == saved.position) {
                        if (SelectedEnd(d, saved.closed_before_bucket) != old->closed_before_bucket)
                            return reject("confirmed publication boundary mismatch");
                    } else if (verify(old->committed_position, old->closed_before_bucket, true))
                        return -1;
                    state.confirmed = *old;
                } else if (saved.next_bucket != begin)
                    return reject("unconfirmed consumption boundary");
                state.cursor.next_bucket = saved.next_bucket;
            }
            if (state.cursor.next_bucket < latest.first_bucket) return reject("publication retention gap");
            states_.push_back(std::move(state));
            // Explicit selections are validated even when no target bucket is closed yet.
            auto probe = config_.config;
            probe.mode = Mode::kSnapshot;
            probe.datasets = {d};
            ApplyProof(latest, probe.datasets[0]);
            probe.datasets[0].scope.begin_bucket = 0;
            probe.datasets[0].scope.end_bucket = 1;
            auto selection = std::make_shared<SnapshotReader>();
            std::atomic_store(&selection_, selection);
            if (cancelled_) selection->Cancel();
            const int selection_rc = selection->Open(std::move(probe), source_, exact_source, latest.session);
            std::atomic_store(&selection_, std::shared_ptr<SnapshotReader>{});
            if (selection_rc != 0 || cancelled_) {
                error_ = selection->LastError();
                return -1;
            }
        }
    } catch (const std::exception& ex) {
        error_ = ex.what();
        return -1;
    }
    opened_ = true;
    return 0;
}
PollCursors PollInput::Cursors() const {
    PollCursors result;
    for (const auto& state : states_) result.emplace(state.request.dataset_id, state.cursor);
    return result;
}
int PollInput::Validate(size_t dataset, const std::string& position, PublishedDatasetProgress* output) {
    const auto& state = states_[dataset];
    const auto& cursor = state.cursor;
    if (progress_->ReadProgress(state.request, position, output)) {
        error_ = progress_->LastError();
        return -1;
    }
    const auto& p = output->progress;
    if (output->binding != cursor.binding || p.dataset_id != state.request.dataset_id)
        error_ = "publication binding changed";
    else if (p.epoch != cursor.epoch)
        error_ = "publication epoch changed";
    else if (output->source_period_ns != cursor.source_period_ns)
        error_ = "publication period changed";
    else if (cursor.next_bucket < output->first_bucket)
        error_ = "publication retention gap";
    else if (p.closed_before_bucket < cursor.closed_before_bucket)
        error_ = "publication prefix regressed";
    else if (p.committed_position == cursor.position && p.closed_before_bucket != cursor.closed_before_bucket)
        error_ = "publication record revised";
    else if (!position.empty() && (p.committed_position != position || !SameSelection(frozen_, *output)))
        error_ = "frozen publication selection changed";
    else
        return 0;
    return -1;
}
BlockPollEvent PollInput::Fail(std::string error) {
    error_ = std::move(error);
    finished_ = true;
    return cancelled_ ? BlockPollEvent{BlockPollEvent::kCancelled, nullptr, ECANCELED}
                      : BlockPollEvent{BlockPollEvent::kError, nullptr, EIO};
}
BlockPollEvent PollInput::PollBlock(int timeout_ms) {
    if (cancelled_) return {BlockPollEvent::kCancelled, nullptr, ECANCELED};
    if (!opened_ || !error_.empty()) return Fail(error_.empty() ? "poll input closed" : error_);
    if (outstanding_) return {BlockPollEvent::kTimeout, nullptr, 0};
    progress_readable_ = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
    if (!cycle_ && std::chrono::steady_clock::now() < next_poll_) {
        std::unique_lock<std::mutex> lock(wait_mutex_);
        wake_.wait_until(lock, std::min(deadline, next_poll_), [&] { return cancelled_.load(); });
        if (cancelled_) return {BlockPollEvent::kCancelled, nullptr, ECANCELED};
        if (std::chrono::steady_clock::now() < next_poll_) return {BlockPollEvent::kTimeout, nullptr, 0};
    }
    try {
        if (!cycle_) {
            bool changed = false;
            for (size_t count = 0; count < states_.size(); ++count) {
                auto& state = states_[dataset_];
                if (Validate(dataset_, "", &frozen_) != 0) return Fail(error_);
                if (frozen_.progress.committed_position != state.confirmed.committed_position) {
                    state.cursor.position = frozen_.progress.committed_position;
                    state.cursor.closed_before_bucket = frozen_.progress.closed_before_bucket;
                    changed = true;
                    break;
                }
                frozen_ = {};
                dataset_ = (dataset_ + 1) % states_.size();
            }
            if (!changed) {
                next_poll_ =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(config_.config.read.poll_interval_ms);
                std::unique_lock<std::mutex> lock(wait_mutex_);
                wake_.wait_until(lock, std::min(deadline, next_poll_), [&] { return cancelled_.load(); });
                return cancelled_ ? BlockPollEvent{BlockPollEvent::kCancelled, nullptr, ECANCELED}
                                  : BlockPollEvent{BlockPollEvent::kTimeout, nullptr, 0};
            }
            const auto& d = config_.config.datasets[dataset_];
            const auto end = SelectedEnd(d, frozen_.progress.closed_before_bucket);
            if (states_[dataset_].cursor.next_bucket < end) {
                auto window = config_;
                window.config.mode = Mode::kSnapshot;
                window.config.datasets = {d};
                ApplyProof(frozen_, window.config.datasets[0]);
                window.config.datasets[0].scope.begin_bucket = states_[dataset_].cursor.next_bucket;
                window.config.datasets[0].scope.end_bucket = end;
                window.sha256_hex = states_[dataset_].cursor.epoch;
                auto created = std::make_shared<SnapshotInput>();
                auto guard = [this, end](SnapshotPage& page) {
                    PublishedDatasetProgress valid;
                    if (Validate(dataset_, frozen_.progress.committed_position, &valid) != 0) return -1;
                    if (page.eof) return 0;
                    return frozen_.verify(states_[dataset_].cursor.next_bucket, end, &page.batch, &error_);
                };
                std::atomic_store(&cycle_, created);
                if (cancelled_) created->Cancel();
                if (created->Initialize(std::move(window), source_, config_.config.source, std::move(guard),
                                        frozen_.session) != 0)
                    return Fail(created->LastError());
                if (cancelled_) {
                    cycle_->Cancel();
                    return {BlockPollEvent::kCancelled, nullptr, ECANCELED};
                }
            }
        }
        if (cycle_) {
            auto event = cycle_->PollBlock(timeout_ms);
            if (event.kind == BlockPollEvent::kData) {
                outstanding_ = event.batch;
                return event;
            }
            if (event.kind != BlockPollEvent::kEof)
                return event.kind == BlockPollEvent::kError ? Fail(error_.empty() ? cycle_->LastError() : error_)
                                                            : event;
            std::atomic_store(&cycle_, std::shared_ptr<SnapshotInput>{});
        }
        frozen_.session.reset();
        PublishedDatasetProgress boundary;
        if (Validate(dataset_, frozen_.progress.committed_position, &boundary) != 0) return Fail(error_);
        if (cancelled_) return {BlockPollEvent::kCancelled, nullptr, ECANCELED};
        auto empty = arrow::RecordBatch::MakeEmpty(InputSchema());
        if (!empty.ok()) return Fail(empty.status().ToString());
        outstanding_ = *empty;
        outstanding_boundary_ = true;
        return {BlockPollEvent::kData, outstanding_, 0};
    } catch (const std::exception& ex) {
        return Fail(ex.what());
    }
}
int PollInput::ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>& block) {
    // Stop wakes PollBlock through Cancel; an already leased batch must still be returned.
    if (!outstanding_ || block != outstanding_) return -1;
    if (outstanding_boundary_) {
        std::lock_guard<std::mutex> lock(wait_mutex_);
        if (!cancelled_) {
            auto& state = states_[dataset_];
            state.confirmed = frozen_.progress;
            state.confirmed.closed_before_bucket =
                SelectedEnd(config_.config.datasets[dataset_], state.confirmed.closed_before_bucket);
            state.cursor.next_bucket = std::max(state.cursor.next_bucket, state.confirmed.closed_before_bucket);
            dataset_ = (dataset_ + 1) % states_.size();
        }
        frozen_ = {};
        outstanding_boundary_ = false;
    } else if (!cycle_ || cycle_->ReleaseBlock(block) != 0)
        return -1;
    outstanding_.reset();
    progress_readable_ = true;
    return 0;
}
int PollInput::ReadInputProgress(BlockInputProgress* output) const {
    // This reads the released batch's confirmed snapshot without starting another database call.
    if (!output || !progress_readable_ || outstanding_ || !error_.empty()) return -1;
    *output = {};
    for (const auto& state : states_)
        if (!state.confirmed.committed_position.empty()) output->datasets.push_back(state.confirmed);
    return 0;
}
void PollInput::Cancel() {
    {
        std::lock_guard<std::mutex> lock(wait_mutex_);
        cancelled_ = true;
    }
    wake_.notify_all();
    auto progress = std::atomic_load(&progress_);
    if (progress) progress->Cancel();
    auto cycle = std::atomic_load(&cycle_);
    if (cycle) cycle->Cancel();
    auto selection = std::atomic_load(&selection_);
    if (selection) selection->Cancel();
}
int PollInput::Close() {
    Cancel();
    outstanding_.reset();
    std::atomic_store(&cycle_, std::shared_ptr<SnapshotInput>{});
    frozen_ = {};
    std::atomic_store(&progress_, std::shared_ptr<IDatabasePublishedProgressReader>{});
    std::atomic_store(&selection_, std::shared_ptr<SnapshotReader>{});
    source_.reset();
    states_.clear();
    outstanding_boundary_ = progress_readable_ = false;
    dataset_ = 0;
    opened_ = false;
    finished_ = true;
    return 0;
}
}  // namespace flowsql::baseliner
