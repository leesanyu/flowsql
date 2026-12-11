// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <common/guid.h>
#include <framework/interfaces/ioperator_analysis_output.h>

namespace flowsql {
const Guid IID_TASK_RESULT_STORE = {0xb061d08a, 0xd7d0, 0x435e, {0x9d, 0x5e, 0x1a, 0xb4, 0x20, 0x30, 0x11, 0x59}};
struct TaskResultPublish {
    TaskResultPublish() = default;
    TaskResultPublish(const TaskResultPublish&) = default;
    TaskResultPublish(TaskResultPublish&&) noexcept = default;
    TaskResultPublish& operator=(TaskResultPublish other) noexcept {
        execution_id.swap(other.execution_id);
        std::swap(statement_index, other.statement_index);
        std::swap(stage_index, other.stage_index);
        producer.swap(other.producer);
        context_json.swap(other.context_json);
        std::swap(analysis, other.analysis);
        primary.swap(other.primary);
        return *this;
    }
    std::string execution_id;
    uint32_t statement_index = 0, stage_index = 0;
    std::string producer;
    std::string context_json = "{}";
    AnalysisOutput analysis;
    std::shared_ptr<arrow::Table> primary;
};
// Concurrent capability owned by the execution-node plugin. Only trusted execution calls Publish.
// Control requests use the published machine Schema; callers must check task access before forwarding.
interface ITaskResultStore {
    virtual ~ITaskResultStore() = default;
    virtual int Publish(const TaskResultPublish& request, std::string* manifest_json, std::string* error) = 0;
    virtual int32_t Query(const std::string& operation, const std::string& request_json,
                          std::string* response_json) = 0;
};
}  // namespace flowsql
