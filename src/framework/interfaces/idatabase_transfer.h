// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/api.h>
#include <framework/interfaces/idatabase_arrow_write.h>
#include <framework/interfaces/idatabase_exploration.h>
#include <functional>

namespace flowsql {
struct TransferLimits {
    int64_t batch_bytes = 128 * 1024;
    int64_t budget_bytes = 4 * 1024 * 1024;
};

struct TransferRelation {
    std::string identity;
    bool writable = true;
    std::vector<ExplorationColumn> columns;
    std::vector<bool> nullable;
};

struct TransferReadStats {
    int64_t driver_peak = 0;
    int64_t conversion_peak = 0;
    int64_t ipc_peak = 0;
    uint64_t fetches = 0;
};

// Synchronous handoff. The consumer finishes using the batch before the next fetch.
// Bind is called once, even for an empty result. Wake registration must be cleared before destruction.
struct TransferConsumer {
    std::function<arrow::Status(std::shared_ptr<arrow::Schema>)> bind;
    std::function<arrow::Status(const std::shared_ptr<arrow::RecordBatch>&)> write;
    std::function<void(std::function<void()>)> wake;
    std::function<bool()> interrupted;
};

// One transfer owns this transport. Cancellation never interrupts an unrelated INSERT.
interface ITransferInsert : IDatabaseArrowWrite {
    virtual void CancelInsert() = 0;
    virtual bool InsertSent() const = 0;
    virtual const char* GetLastError() = 0;
};

interface IDatabaseTransfer {
    virtual ~IDatabaseTransfer() = default;
    virtual std::unique_ptr<ITransferInsert> OpenTransferInsert() = 0;
    // An absent target has no columns. A catalog failure must not be treated as absence.
    virtual arrow::Result<TransferRelation> InspectTransfer(const std::string& table) = 0;
    virtual arrow::Status ReadTransfer(const std::string& sql, const TransferLimits& limits,
                                       const TransferConsumer& consumer, TransferReadStats* stats) = 0;
};
}  // namespace flowsql
