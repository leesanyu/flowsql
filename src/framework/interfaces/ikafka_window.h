// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <framework/interfaces/ikafka_connection_service.h>
#include <vector>

namespace flowsql {
struct KafkaWindowTarget {
    std::string topic, cluster_id;
};
struct KafkaWindowBinding {
    std::vector<int32_t> partitions;
    std::string commit_policy, offset_reset;
    uint64_t channel_revision = 0, connection_revision = 0;
};

// Optional capabilities on an exclusive structured reader and an opened event writer.
interface IKafkaWindowSource {
    virtual ~IKafkaWindowSource() = default;
    // Called before the first PollBlock. Hold the entire Topic for a single assignment epoch.
    virtual int AcquireWindows(const KafkaWindowTarget& target, KafkaWindowBinding* binding) = 0;
    virtual int CheckAssignment() = 0;
};
interface IKafkaWindowSink {
    virtual ~IKafkaWindowSink() = default;
    virtual int WindowTarget(KafkaWindowTarget * target) const = 0;
};
}  // namespace flowsql
