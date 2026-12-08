// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <operators/npm_basic/modules/tls/npm_tls_certificate.h>
#include <algorithm>
#include <cassert>
#include "npm_tls_test_fixture.h"
namespace npm = flowsql::npm;
namespace fixture = flowsql::npm::test;
using Status = npm::NpmTlsMetadataStatus;
using Error = npm::NpmTlsCertificateError;

npm::NpmTlsCertificateFacts Parse(const std::string& body, const npm::NpmTlsConfig& config, size_t fragment = 1,
                                  size_t* peak = nullptr) {
    npm::NpmTlsCertificateParser parser(config);
    parser.Begin(static_cast<uint32_t>(body.size()));
    for (size_t i = 0; i < body.size(); i += fragment) {
        assert(parser.Append(std::string_view(body).substr(i, std::min(fragment, body.size() - i))) == Error::kNone);
        if (peak) *peak = std::max(*peak, parser.RetainedBytes());
    }
    assert(parser.Finish(123) == Error::kNone);
    return parser.Facts();
}
int main() {
    npm::NpmTlsConfig config;
    const auto leaf = fixture::Leaf();
    for (size_t split : {size_t{1}, size_t{7}, size_t{256}, size_t{65536}}) {
        size_t peak = 0;
        auto facts = Parse(fixture::Certificate(leaf, 16), config, split, &peak);
        assert(facts.status == Status::kComplete && facts.count == 16 && facts.complete_at_ns == 123);
        assert(facts.leaf_sha256 == fixture::kLeafSha256 && facts.leaf_der_bytes == leaf.size());
        assert(facts.subject == "CN=example.com,O=FlowSQL Test" && facts.issuer == facts.subject);
        assert(facts.not_before_unix_s == fixture::kLeafBefore && facts.not_after_unix_s == fixture::kLeafAfter);
        assert(facts.validity_status == Status::kComplete && peak <= leaf.size());
    }
    auto future = leaf;
    future.replace(future.find("20500102000000Z"), 15, "99991231235959Z");
    auto facts = Parse(fixture::Certificate(future), config);
    assert(facts.status == Status::kComplete && facts.not_after_unix_s == 253402300799LL);
    auto invalid = leaf;
    invalid.replace(invalid.find("20500102000000Z"), 15, "20501302000000Z");
    facts = Parse(fixture::Certificate(invalid), config);
    assert(facts.status == Status::kComplete && facts.validity_status == Status::kInvalid && !facts.not_after_unix_s);
    auto backwards = leaf;
    backwards.replace(backwards.find("20500102000000Z"), 15, "20480102000000Z");
    assert(Parse(fixture::Certificate(backwards), config).validity_status == Status::kInvalid);
    config.max_certificate_field_bytes = 8;
    facts = Parse(fixture::Certificate(leaf), config);
    assert(facts.status == Status::kComplete && !facts.subject && facts.subject_status == Status::kTooLong &&
           !facts.issuer);
    config = {};
    config.max_certificate_count = 1;
    facts = Parse(fixture::Certificate(leaf, 2), config);
    assert(facts.status == Status::kLimitExceeded && facts.reason == "count_limit" && !facts.leaf_sha256 &&
           !facts.count);
    config = {};
    config.max_leaf_certificate_bytes = 100;
    facts = Parse(fixture::Certificate(leaf), config);
    assert(facts.status == Status::kLimitExceeded && facts.reason == "leaf_limit");
    config = {};
    config.max_certificate_message_bytes = 20;
    facts = Parse(fixture::Certificate(leaf), config);
    assert(facts.status == Status::kLimitExceeded && facts.reason == "message_limit");
    config = {};
    for (auto body : {std::string("\x00\x00\x00", 3), fixture::Certificate("bad"), fixture::Certificate(leaf + "tail")})
        assert(Parse(body, config).status == Status::kMalformed);
    auto body = fixture::Certificate(leaf);
    body[2] = 0;
    assert(Parse(body, config).reason == "invalid_list");
    body = fixture::Certificate(leaf);
    body[5] = 0xff;
    assert(Parse(body, config).reason == "invalid_list");
    npm::NpmTlsCertificateParser parser(config);
    parser.Begin(1000);
    assert(parser.Append(std::string("\x00\x03", 2)) == Error::kNone);
    assert(parser.Facts().status == Status::kIncomplete && !parser.Facts().leaf_sha256);
}
