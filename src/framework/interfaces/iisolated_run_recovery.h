// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <common/typedef.h>
#include <framework/interfaces/idatabase_channel.h>
#include <string>

namespace flowsql {
struct IsolatedRunRequest {
    std::string previous_task_id, exact_source, with_params_json, evidence_json;
    IDatabaseChannel* target;  // Borrowed for this inspection only.
};
struct IsolatedRunDecision {
    std::string previous_run_id;  // Empty when isolation cannot be proved.
    std::string reason;
};
// Optional capability of the bound block operator. Inspect only, without opening a writer or consuming input.
interface IIsolatedRunRecovery {
    virtual ~IIsolatedRunRecovery() = default;
    virtual IsolatedRunDecision InspectRun(const IsolatedRunRequest& request) const = 0;
};
}  // namespace flowsql
