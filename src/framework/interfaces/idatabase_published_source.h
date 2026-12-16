// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/iblock_transform_database_input.h>
#include <framework/interfaces/idatabase_snapshot_source.h>
#include <functional>
#include <variant>

namespace flowsql {
const Guid IID_DATABASE_PUBLISHED_SOURCE = {
    0xa932e75f, 0x3762, 0x4059, {0xa6, 0x44, 0xef, 0x71, 0xa9, 0x29, 0x4d, 0x62}};
const Guid IID_PUBLISHED_DATASET_PROVIDER = {
    0x310bc538, 0xd311, 0x4f42, {0x87, 0x90, 0x5d, 0x1e, 0xfb, 0x03, 0xc7, 0x58}};

struct PublishedProjection {
    std::string time_column;
    int64_t time_unit_ns = 0;  // zero for bucket numbers
    std::vector<std::string> identity, measures;
};
struct PublishedDatasetRequest {
    std::string dataset_id, schema, relation, producer_scope;
    int64_t bucket_ns = 0;
    std::string contract;
    PublishedProjection projection;
};
struct PublishedSource {
    std::string instance, dialect, database, schema, relation;
};
using PublishedValue = std::variant<bool, int64_t, uint64_t, double, std::string>;
struct PublishedConstraint {
    std::string column, op;  // eq, ne, lt, le, gt, ge. All constraints are conjunctive.
    PublishedValue value;
};
struct PublishedDatasetProgress {
    BlockDatasetProgress progress;
    int64_t source_period_ns = 0;  // zero for sources without a fixed period
    int64_t first_bucket = 0;
    // Adapter freezes the fields, constraints and verifier for this exact request, epoch and record.
    std::shared_ptr<arrow::Schema> required;
    std::vector<PublishedConstraint> constraints;
    // Verify all raw rows before aggregation. May remove producer metadata rows only.
    std::function<int(int64_t, int64_t, std::shared_ptr<arrow::RecordBatch>*, std::string*)> verify;
    bool immutable = false;  // required when the backend cannot hold a consistent read transaction
    // Supplied by the channel. Reuse this exact proof session for all pages.
    std::string binding, schema;
    std::shared_ptr<IDatabaseSnapshotSession> session;
};
interface IPublishedDatasetAdapter {
    virtual ~IPublishedDatasetAdapter() = default;
    virtual const char* Identity() const = 0;
    // Session borrowed for this call. A successful proof guarantees an immutable, retained complete prefix.
    virtual int ReadProgress(IDatabaseSnapshotSession & session, const PublishedDatasetRequest& request,
                             const std::string& position, PublishedDatasetProgress* output, std::string* error) = 0;
};
interface IPublishedDatasetProvider {
    virtual ~IPublishedDatasetProvider() = default;
    // No I/O. Empty lease means no match. Returned adapter is task private and outlives its proofs.
    virtual std::shared_ptr<IPublishedDatasetAdapter> Bind(const PublishedSource& source, const std::string& contract)
        const = 0;
};
// Optional diagnostic for block sources. Borrowed until the next serialized call.
interface IPublishedInputDiagnostics {
    virtual ~IPublishedInputDiagnostics() = default;
    virtual const std::string& LastError() const = 0;
};
interface IDatabasePublishedProgressReader {
    virtual ~IDatabasePublishedProgressReader() = default;
    // Empty selects latest. Nonempty must resolve the exact record. Failure clears output.
    virtual int ReadProgress(const PublishedDatasetRequest& request, const std::string& position,
                             PublishedDatasetProgress* output) = 0;
    virtual void Cancel() = 0;
    virtual std::string LastError() const = 0;
};
interface IDatabasePublishedSource {
    virtual ~IDatabasePublishedSource() = default;
    // Task-private reader. Caller retains source and plugin ownership until all calls and proofs finish.
    virtual int CreatePublishedProgressReader(const DatabaseSnapshotOptions& options,
                                              std::shared_ptr<IDatabasePublishedProgressReader>* output) = 0;
};
}  // namespace flowsql
