// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <framework/interfaces/imanaged_dataset.h>
#include <common/iquerier.hpp>
#include <unordered_map>

namespace flowsql::database {
class IDbSession;
struct PhysicalRelation {
    ManagedRelation relation;
    ExplorationResult columns;
    std::string signature;
    bool identity_known = false;
};
struct ManagedSource {
    ManagedSource(const std::unordered_map<std::string, std::string>& config, const std::string& file,
                  IQuerier* plugins);
    ManagedRelation base;
    std::string path, registry, target;
    IQuerier* plugins;
    int Declare(IDbSession& session, const std::string& producer, const std::vector<std::string>& names,
                DataSemanticsError* error) const;
    int Resolve(IDbSession& session, PhysicalRelation* physical, ManagedDatasetMetadata* out, DataSemanticsError* error,
                int64_t deadline, bool discovery) const;
};
int InspectPhysical(PhysicalRelation* physical, const std::string& path, const ManagedCatalogQuery& query,
                    DataSemanticsError* error);
}  // namespace flowsql::database
