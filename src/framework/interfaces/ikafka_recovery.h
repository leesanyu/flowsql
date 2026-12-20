// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/ikafka_consumer_session.h>

namespace flowsql {
// Read-only check. Never joins the consumer group, resets or commits positions.
interface IKafkaRecoverySession {
    virtual ~IKafkaRecoverySession() = default;
    virtual std::string ClusterId() const = 0;
    virtual int VerifyCommitted(const std::vector<KafkaOffset>& positions) = 0;
};
// On an exclusive reader, before polling. Require one full assignment at exactly these offsets.
interface IKafkaRecoverySource {
    virtual ~IKafkaRecoverySource() = default;
    virtual int Resume(const std::vector<KafkaOffset>& positions) = 0;
};
}  // namespace flowsql
