// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/idatabase_channel.h>
#include <memory>
#include <string>

namespace flowsql {
struct CheckpointRecovery {
    std::string run_id, task_key, config_hash;
    int64_t generation = 0, lease_remaining_ms = 0;
};
// The provider verifies a published checkpoint and the source without acquiring a writer or advancing it.
interface ICheckpointRecovery {
    virtual ~ICheckpointRecovery() = default;
    virtual int InspectCheckpoint(const char* with, const char* exact_source, std::shared_ptr<IDatabaseChannel> source,
                                  IDatabaseChannel* target, CheckpointRecovery* checkpoint) = 0;
};
}  // namespace flowsql
