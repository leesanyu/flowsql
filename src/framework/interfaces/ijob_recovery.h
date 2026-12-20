// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <common/guid.h>
#include <common/typedef.h>
#include <cstdint>
#include <string>

namespace flowsql {
const Guid IID_JOB_RECOVERY = {0x2a86df79, 0x1382, 0x4e9a, {0xbe, 0x7a, 0x91, 0x47, 0x19, 0xd1, 0x9a, 0x05}};
struct JobExecution {
    std::string trigger, bindings, evidence;
    std::string job_id;
    int64_t revision;
};
// Scheduler uses only its current execution id. Evidence is persisted synchronously before crossing a delivery
// boundary.
interface IJobRecovery {
    virtual ~IJobRecovery() = default;
    virtual int GetExecution(const std::string& task_id, JobExecution* execution) = 0;
    virtual int RecordEvidence(const std::string& task_id, const std::string& evidence) = 0;
};
}  // namespace flowsql
