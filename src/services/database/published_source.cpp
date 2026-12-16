// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "published_source.h"

#include <atomic>
#include <common/channel_dataset.hpp>
#include <map>

#include "managed_dataset.h"

namespace flowsql::database {
namespace {
class PublishedReader final : public IDatabasePublishedProgressReader {
 public:
    PublishedReader(IDatabaseSnapshotSource* channel, std::shared_ptr<const ManagedSource> source,
                    DatabaseSnapshotOptions options)
        : channel_(channel), source_(std::move(source)), options_(options) {
        options_.consistent_transaction = source_->base.dialect != "clickhouse";
    }

    int ReadProgress(const PublishedDatasetRequest& request, const std::string& position,
                     PublishedDatasetProgress* output) override {
        if (!output) return -1;
        *output = {};
        const auto& base = source_->base;
        if (cancelled_) return Fail("publication cancelled");
        if (base.instance.empty() || request.dataset_id.empty() || request.contract.empty() ||
            request.relation.empty() || request.producer_scope.empty() || request.bucket_ns <= 0)
            return Fail("incomplete publication binding");
        PublishedSource relation{base.instance, base.dialect, base.database,
                                 request.schema.empty() ? base.schema : request.schema, request.relation};
        if (relation.schema != base.schema && base.dialect != "postgres")
            return Fail("publication outside source database");
        auto& adapter = adapters_[request.dataset_id];
        if (!adapter) {
            int matches = 0;
            std::shared_ptr<IPublishedDatasetAdapter> selected;
            if (source_->plugins->Traverse(IID_PUBLISHED_DATASET_PROVIDER, [&](void* ptr) {
                    auto match = static_cast<IPublishedDatasetProvider*>(ptr)->Bind(relation, request.contract);
                    if (match) {
                        selected = std::move(match);
                        ++matches;
                    }
                    return 0;
                }))
                return Fail("publication provider discovery failed");
            if (matches != 1) return Fail(matches ? "ambiguous publication adapter" : "publication adapter missing");
            adapter = std::move(selected);
        }
        const std::string identity = adapter->Identity();
        if (identity.empty()) return Fail("empty publication adapter identity");
        std::string binding;
        for (const auto& part : {source_->target, base.instance, base.database, relation.schema, relation.relation,
                                 request.contract, identity, request.producer_scope, std::to_string(request.bucket_ns)})
            binding += std::to_string(part.size()) + ":" + part;
        binding = dataset::Hash(binding);
        auto [it, inserted] = bindings_.emplace(request.dataset_id, binding);
        if (!inserted && it->second != binding) return Fail("publication binding changed");

        std::shared_ptr<IDatabaseSnapshotSession> session;
        if (channel_->CreateSnapshotSession(options_, &session)) return Fail("publication snapshot unavailable");
        std::atomic_store(&active_, session);
        struct Clear {
            std::shared_ptr<IDatabaseSnapshotSession>* active;
            ~Clear() { std::atomic_store(active, std::shared_ptr<IDatabaseSnapshotSession>{}); }
        } clear{&active_};
        if (cancelled_) return Fail("publication cancelled");
        PublishedDatasetProgress proof;
        if (adapter->ReadProgress(*session, request, position, &proof, &error_)) return -1;
        if (cancelled_) return Fail("publication cancelled");
        const auto& record = proof.progress;
        if (record.dataset_id != request.dataset_id || record.epoch.empty() || record.committed_position.empty() ||
            (!position.empty() && record.committed_position != position) ||
            proof.first_bucket > record.closed_before_bucket || proof.source_period_ns < 0 ||
            (proof.source_period_ns && request.bucket_ns % proof.source_period_ns) || !proof.required ||
            !proof.verify || (!options_.consistent_transaction && !proof.immutable))
            return Fail("invalid or incomplete publication proof");
        proof.binding = std::move(binding);
        proof.schema = relation.schema;
        proof.session = std::move(session);
        *output = std::move(proof);
        return 0;
    }
    void Cancel() override {
        cancelled_ = true;
        auto active = std::atomic_load(&active_);
        if (active) active->Cancel();
    }
    std::string LastError() const override { return error_; }

 private:
    int Fail(std::string error) {
        error_ = std::move(error);
        return -1;
    }
    IDatabaseSnapshotSource* channel_;
    std::shared_ptr<const ManagedSource> source_;
    DatabaseSnapshotOptions options_;
    std::map<std::string, std::shared_ptr<IPublishedDatasetAdapter>> adapters_;
    std::map<std::string, std::string> bindings_;
    std::shared_ptr<IDatabaseSnapshotSession> active_;
    std::atomic<bool> cancelled_{false};
    std::string error_;
};
}  // namespace
std::shared_ptr<IDatabasePublishedProgressReader> MakePublishedReader(IDatabaseSnapshotSource* channel,
                                                                      std::shared_ptr<const ManagedSource> source,
                                                                      DatabaseSnapshotOptions options) {
    return std::make_shared<PublishedReader>(channel, std::move(source), options);
}
}  // namespace flowsql::database
