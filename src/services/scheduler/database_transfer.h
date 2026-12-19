// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/core/sql_parser.h>
#include <framework/interfaces/idatabase_transfer.h>
#include <framework/interfaces/iresult_sink.h>
#include "task_result_store.h"

namespace flowsql::scheduler {
struct DatabaseDelivery : ResultSinkReport {
    TransferLimits limits;
    TransferReadStats read;
    uint64_t rolled_back_rows = 0, batches = 0, confirmed_batches = 0;
    int64_t pending_peak = 0, driver_reservation = 0, accounted_peak = 0;
    int64_t write_peak = 0, snapshot_peak = 0, first_batch_us = -1, first_confirmation_us = -1;
    std::string confirmation, target;
    std::shared_ptr<arrow::Schema> schema;
    std::unique_ptr<StagedResultSnapshot> snapshot;
    std::string ReportJson() const;
};

arrow::Status TransferDatabase(IDatabaseChannel& source, IDatabaseChannel& target, const SqlStatement& stmt,
                               TaskResultStore* capture, DatabaseDelivery* delivery);
}  // namespace flowsql::scheduler
