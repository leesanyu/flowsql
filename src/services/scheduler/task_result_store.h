// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <framework/interfaces/itask_result_store.h>
#include <sqlite3.h>
#include <common/channel_dataset.hpp>
#include <functional>
#include <mutex>

namespace flowsql::scheduler {
struct TaskResultStorageOptions {
    std::string directory = "./task-results";
    uint64_t task_bytes = 64ULL * 1024 * 1024;
    uint64_t total_bytes = 1024ULL * 1024 * 1024;
    uint64_t retention_ms = 7ULL * 24 * 60 * 60 * 1000;
    std::function<int64_t()> clock = dataset::Now;
};
class TaskResultStore final : public ITaskResultStore {
 public:
    explicit TaskResultStore(TaskResultStorageOptions options);
    ~TaskResultStore() override;
    int Publish(const TaskResultPublish&, std::string*, std::string*) override;
    int32_t Query(const std::string&, const std::string&, std::string*) override;

 private:
    void Cleanup();
    dataset::Json Manifest(const std::string& execution, const std::string& result);
    std::shared_ptr<arrow::Table> Load(const dataset::Value& manifest, const std::string& dataset);
    dataset::Json Dispatch(const std::string& operation, const dataset::Value& request);
    TaskResultStorageOptions options_;
    sqlite3* db_ = nullptr;
    int lock_ = -1;
    std::mutex mutex_;
};
}  // namespace flowsql::scheduler
