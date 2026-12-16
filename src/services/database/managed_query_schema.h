// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/result.h>
#include <arrow/type.h>
#include <framework/interfaces/imanaged_dataset.h>

namespace flowsql::database {
class IDbSession;
struct ManagedProjection {
    ManagedDatasetMetadata info;
    std::vector<std::string> columns;
    arrow::Result<std::shared_ptr<arrow::Schema>> Bind(const std::shared_ptr<arrow::Schema>& physical) const;
};
arrow::Result<ManagedProjection> ResolveProjection(IDbSession& session, std::string_view query);
}  // namespace flowsql::database
