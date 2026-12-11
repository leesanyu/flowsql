// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/iaccess_tools.h>
#include <sqlite3.h>
#include <mutex>

namespace flowsql::artifacts {
struct Quota {
    uint64_t bytes = 268435456;
    uint64_t objects = 10000;
};

// Persistent records and successful request receipts share a transaction.
// No TTL or deletion: a report revision pins its evidence for its entire lifetime.
class ArtifactStore {
 public:
    explicit ArtifactStore(const std::string& path);
    ~ArtifactStore();
    dataset::Json Retry(const std::string& owner, const std::string& request, const std::string& digest);
    dataset::Json Operation(const std::string& owner, const std::string& request);
    dataset::Json Evidence(const std::string& owner, const std::string& id);
    dataset::Json Report(const std::string& owner, const std::string& id, uint64_t revision = 0);
    dataset::Json Selection(const std::string& owner, const std::string& id);
    dataset::Json SaveSelection(const std::string& owner, const dataset::Value& arguments, const Quota& quota);
    dataset::Json List(const std::string& owner, const std::string& kind, uint64_t offset, uint64_t limit);
    dataset::Json SaveEvidence(const std::string& owner, const dataset::Value& arguments,
                               const dataset::Value& verified_snapshot, const Quota& quota);
    dataset::Json SaveReport(const std::string& owner, const dataset::Value& arguments, const Quota& quota);
    dataset::Json SaveCapturedReport(const std::string& owner, const dataset::Value& public_arguments,
                                     const dataset::Value& verified_report, const Quota& quota);

    // Export state and output are durable; report/evidence are never changed.
    // ClaimExport is used by the single worker and returns null when idle.
    dataset::Json BeginExport(const std::string& owner, const dataset::Value& arguments, const Quota& quota);
    dataset::Json ClaimExport();
    dataset::Json ExportContent(const std::string& owner, const dataset::Value& operation);
    dataset::Json CancelExport(const std::string& owner, const std::string& operation);
    void CompleteExport(const std::string& owner, const std::string& operation, const std::string& bytes,
                        const Quota& quota);
    void FailExport(const std::string& owner, const std::string& operation, const std::string& code);
    dataset::Json ReadExport(const std::string& owner, const std::string& operation, uint64_t offset, uint64_t limit);

 private:
    void CheckQuota(const std::string& owner, uint64_t bytes, uint64_t objects, const Quota& quota);
    dataset::Json RetryLocked(const std::string&, const std::string&, const std::string&);
    dataset::Json ReadLocked(const std::string&, const std::string&, const std::string&, uint64_t);
    dataset::Json Publish(const std::string&, const dataset::Value&, const std::string&, dataset::Json,
                          const std::string&, uint64_t, const Quota&);
    void ValidateReport(const std::string&, const dataset::Value&);
    sqlite3* db_ = nullptr;
    int lock_ = -1;
    std::mutex mutex_;
};
}  // namespace flowsql::artifacts
