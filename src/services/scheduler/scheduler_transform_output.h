// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <common/error_code.h>
#include <framework/core/json_error_builder.h>
#include <framework/core/sql_parser.h>
#include <framework/interfaces/iblock_transform_operator.h>
#include <framework/interfaces/iblock_transform_result_output.h>
#include <framework/interfaces/idatabase_factory.h>
#include <common/iquerier.hpp>
#include "scheduler_internal_utils.h"

namespace flowsql::scheduler {
inline bool ValidSnapshotTransform(const SqlStatement& stmt) {
    return stmt.operators.size() == 1 && stmt.columns.empty() && stmt.stage_filters.empty();
}

// The lease and strings outlive the binding borrowed by the transform task.
struct TransformDestination {
    std::shared_ptr<IDatabaseChannel> database;
    std::string category, name, relation;
    bool result_output = false;

    int Describe(IBlockTransformOperator* provider, const SqlStatement& stmt, std::string* response) {
        auto* result = dynamic_cast<IBlockTransformResultOutputProvider*>(provider);
        result_output = stmt.operators.size() == 1 && result && result->SupportsResultOutput();
        if (stmt.dest.empty() || IsDataframeRefName(stmt.dest) || stmt.dest.rfind("kafka.", 0) == 0) return error::OK;
        if (stmt.operators.size() != 1 || !ParseDatabaseDestination(stmt.dest, &category, &name, &relation) ||
            (!relation.empty() && !result_output) ||
            (category != "sqlite" && category != "mysql" && category != "postgres" && category != "clickhouse")) {
            *response =
                BuildErrorJson("managed block transform requires one operator and a two-part database destination");
            return error::BAD_REQUEST;
        }
        return error::OK;
    }

    int Resolve(IQuerier* querier, IBlockTransformOperator* provider, const SqlStatement& stmt, std::string* response) {
        const auto rc = Describe(provider, stmt, response);
        if (rc != error::OK || name.empty()) return rc;
        auto* leases = static_cast<IDatabaseChannelLeaseProvider*>(querier->First(IID_DATABASE_CHANNEL_LEASE_PROVIDER));
        if (!leases) {
            *response = BuildErrorJson("database channel lease provider unavailable");
            return error::UNAVAILABLE;
        }
        database = leases->AcquireChannel(category.c_str(), name.c_str());
        if (!database || !database->IsOpened() || !database->IsConnected() || category != database->Category() ||
            name != database->Name()) {
            *response = BuildErrorJson("managed database destination is unavailable: " + stmt.dest);
            return error::BAD_REQUEST;
        }
        return error::OK;
    }
};
}  // namespace flowsql::scheduler
