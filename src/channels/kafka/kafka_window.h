// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <common/typedef.h>
#include <string>

namespace flowsql::channels::kafka {
struct KafkaWindowTarget {
    std::string topic, cluster_id;
};
interface IKafkaWindowSink {
    virtual ~IKafkaWindowSink() = default;
    virtual int WindowTarget(KafkaWindowTarget * target) const = 0;
};
}  // namespace flowsql::channels::kafka
