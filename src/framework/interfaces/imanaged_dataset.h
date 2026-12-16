// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <framework/interfaces/idata_semantics_registry.h>
#include <framework/interfaces/idatabase_exploration.h>
#include <functional>

namespace flowsql {
const Guid IID_MANAGED_DATASET_PROVIDER = {
    0xb19bf671, 0x7cc1, 0x47dd, {0xa1, 0xde, 0x73, 0x47, 0x55, 0xc0, 0xa8, 0xe0}};

struct ManagedRelation {
    std::string instance, dialect, database, schema, name, identity;
    std::vector<ExplorationColumn> fields;
};
struct ManagedDatasetMetadata {
    std::string producer, entity, role, resource, schema_canonical;
    // Optional full relation schema in physical order. The host owns all results after inspection.
    std::shared_ptr<arrow::Schema> schema;
};

// Borrowed for Inspect only. Bound text parameters, read-only SELECT on the same source under its deadline.
using ManagedCatalogQuery = std::function<int(const std::string&, const std::vector<std::string>&, ExplorationResult*)>;

interface IManagedDatasetProvider {
    virtual ~IManagedDatasetProvider() = default;
    virtual const char* Producer() const = 0;
    // Cheap candidate filter only. A positive answer never proves ownership.
    virtual bool Candidate(const ManagedRelation& relation) const = 0;
    // Concurrent. Return zero and empty metadata for no match. A directory error is never a miss.
    virtual int Inspect(const ManagedRelation& relation, const ManagedCatalogQuery& query,
                        ManagedDatasetMetadata* output, DataSemanticsError* error) const = 0;
};

// Optional database channel capability. Publish only verified, already created local relations.
// The source and its default database/schema are supplied by the channel, never by the caller.
interface IManagedDatasetRegistry {
    virtual ~IManagedDatasetRegistry() = default;
    virtual int DeclareManaged(const std::string& producer, const std::vector<std::string>& relations,
                               DataSemanticsError* error) = 0;
};
}  // namespace flowsql
