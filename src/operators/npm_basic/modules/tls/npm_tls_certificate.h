// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef FLOWSQL_NPM_TLS_CERTIFICATE_H_
#define FLOWSQL_NPM_TLS_CERTIFICATE_H_

#include "npm_tls_contract.h"

namespace flowsql::npm {

enum class NpmTlsCertificateError : uint8_t { kNone, kAllocationFailed, kCryptoUnavailable };

/** One TLS 1.2 Certificate body. Only one bounded leaf encoding is retained; input is callback-borrowed. */
class NpmTlsCertificateParser final {
 public:
    explicit NpmTlsCertificateParser(const NpmTlsConfig& config) : config_(config) {}
    void Begin(uint32_t body_length);
    NpmTlsCertificateError Append(std::string_view bytes);
    NpmTlsCertificateError Finish(std::optional<int64_t> complete_at_ns);
    const NpmTlsCertificateFacts& Facts() const noexcept { return facts_; }
    size_t RetainedBytes() const noexcept { return leaf_.capacity(); }

 private:
    void Fail(NpmTlsMetadataStatus status, const char* reason);
    const NpmTlsConfig& config_;
    NpmTlsCertificateFacts facts_;
    NpmTlsCertificateFacts leaf_facts_;
    std::string leaf_;
    uint32_t length_value_ = 0;
    uint8_t length_bytes_ = 0;
    bool list_length_seen_ = false;
    uint32_t list_remaining_ = 0;
    uint32_t item_remaining_ = 0;
    uint16_t count_ = 0;
};

}  // namespace flowsql::npm
#endif  // FLOWSQL_NPM_TLS_CERTIFICATE_H_
