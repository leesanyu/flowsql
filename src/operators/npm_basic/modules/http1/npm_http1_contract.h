// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef FLOWSQL_NPM_HTTP1_CONTRACT_H_
#define FLOWSQL_NPM_HTTP1_CONTRACT_H_

#include <operators/npm_basic/npm_protocol_contract.h>
#include <operators/npm_basic/npm_tcp_stream_contract.h>
#include <array>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace flowsql::npm {

constexpr int64_t kNpmHttp1DefaultResponseTimeoutNs = 5'000'000'000;
constexpr int64_t kNpmHttp1MinResponseTimeoutNs = 1'000'000;
constexpr int64_t kNpmHttp1MaxResponseTimeoutNs = 300'000'000'000;
constexpr uint32_t kNpmHttp1DefaultMaxPendingPerSession = 128;
constexpr uint32_t kNpmHttp1MaxPendingPerSession = 4096;
constexpr uint32_t kNpmHttp1DefaultMaxHeaderBytes = 65536;
constexpr uint32_t kNpmHttp1MinHeaderBytes = 1024;
constexpr uint32_t kNpmHttp1MaxHeaderBytes = 1048576;
constexpr std::size_t kNpmHttp1MaxPrimaryLabels = 256;

/** Task-owned configuration; no JSON, matcher, or borrowed stream views survive preparation. */
struct NpmHttp1Config {
    std::vector<uint32_t> primary_label_ids;
    int64_t response_timeout_ns = kNpmHttp1DefaultResponseTimeoutNs;
    uint32_t max_pending_per_session = kNpmHttp1DefaultMaxPendingPerSession;
    uint32_t max_header_bytes = kNpmHttp1DefaultMaxHeaderBytes;
    bool save_uri_query = false;
    bool request_labeling = false;
    bool extra_headers = false;
    uint32_t max_uri_bytes = 2048;
    uint32_t max_uri_query_bytes = 4096;
    uint32_t max_field_bytes = 4096;
};

enum class NpmHttp1Version : uint8_t { k10, k11 };
enum class NpmHttp1Framing : uint8_t { kNoBody, kContentLength, kChunked, kCloseDelimited };

enum class NpmHttp1Field : uint8_t {
    kUri,
    kUriQuery,
    kHost,
    kRequestHost,
    kUserAgent,
    kReferer,
    kContentType,
    kContentEncoding,
    kServer,
    kCount
};
enum class NpmHttp1FieldStatus : uint8_t {
    kAbsent,
    kComplete,
    kNotSaved,
    kTruncated,
    kIncomplete,
    kUnavailable,
    kTooLong,
    kAmbiguous,
    kInvalid
};
inline const char* NpmHttp1FieldStatusName(NpmHttp1FieldStatus status) {
    constexpr const char* names[] = {"absent",      "complete", "not_saved", "truncated", "incomplete",
                                     "unavailable", "too_long", "ambiguous", "invalid"};
    return names[static_cast<size_t>(status)];
}
struct NpmHttp1FieldInfo {
    uint64_t length = 0;
    NpmHttp1FieldStatus status = NpmHttp1FieldStatus::kAbsent;
};

/** Capture span of accepted stream bytes. Completion requires a supported message boundary. */
struct NpmHttp1MessageMetrics {
    uint64_t header_bytes = 0;
    uint64_t body_bytes = 0;
    uint64_t message_bytes = 0;
    std::optional<int64_t> start_at_ns;
    std::optional<int64_t> last_at_ns;
    std::optional<int64_t> end_at_ns;
    bool times_known = true;
    bool complete = false;
};

/** Owned, safely parsed header facts. A missing capture time remains null. */
struct NpmHttp1MessageHead {
    bool is_response = false;
    NpmHttp1Version version = NpmHttp1Version::k11;
    std::optional<std::string> method;
    std::optional<std::string> uri;
    std::optional<std::string> uri_query;
    std::optional<std::string> host;
    std::optional<std::string> request_host;
    std::optional<uint16_t> request_port;
    std::optional<std::string> authority_source;
    std::optional<std::string> target_form;
    std::optional<std::string> user_agent;
    std::optional<std::string> referer;
    std::optional<std::string> content_type;
    std::optional<std::string> content_encoding;
    std::optional<std::string> server;
    std::array<NpmHttp1FieldInfo, static_cast<size_t>(NpmHttp1Field::kCount)> fields{};
    std::optional<uint64_t> content_length;
    std::optional<uint32_t> request_label_id;
    bool labeling_enabled = false;
    bool labeling_complete = false;
    NpmHttp1MessageMetrics metrics;
    std::optional<uint16_t> status_code;
    NpmHttp1Framing framing = NpmHttp1Framing::kNoBody;
    std::optional<int64_t> complete_at_ns;
};

inline constexpr std::array<std::optional<std::string> NpmHttp1MessageHead::*,
                            static_cast<size_t>(NpmHttp1Field::kCount)>
    kNpmHttp1TextMembers = {
        &NpmHttp1MessageHead::uri,          &NpmHttp1MessageHead::uri_query,        &NpmHttp1MessageHead::host,
        &NpmHttp1MessageHead::request_host, &NpmHttp1MessageHead::user_agent,       &NpmHttp1MessageHead::referer,
        &NpmHttp1MessageHead::content_type, &NpmHttp1MessageHead::content_encoding, &NpmHttp1MessageHead::server};

/** Fixed output text mapping; save options never change the Schema. */
struct NpmHttp1TextColumn {
    const char* name;
    NpmHttp1Field field;
    bool response;
};
inline constexpr std::array<NpmHttp1TextColumn, 11> kNpmHttp1TextColumns = {{
    {"uri", NpmHttp1Field::kUri, false},
    {"uri_query", NpmHttp1Field::kUriQuery, false},
    {"host", NpmHttp1Field::kHost, false},
    {"request_host", NpmHttp1Field::kRequestHost, false},
    {"user_agent", NpmHttp1Field::kUserAgent, false},
    {"referer", NpmHttp1Field::kReferer, false},
    {"request_content_type", NpmHttp1Field::kContentType, false},
    {"request_content_encoding", NpmHttp1Field::kContentEncoding, false},
    {"response_content_type", NpmHttp1Field::kContentType, true},
    {"response_content_encoding", NpmHttp1Field::kContentEncoding, true},
    {"server", NpmHttp1Field::kServer, true},
}};
inline constexpr size_t kNpmHttp1ColumnCount = 86;

/** Per-direction private state; retained bytes must be budgeted before allocation. */
struct NpmHttp1DirectionState {
    NpmTcpStreamOrigin origin = NpmTcpStreamOrigin::kUnknown;
    std::string header_bytes;
    uint32_t header_bytes_seen = 0;
    uint64_t body_remaining = 0;
    uint64_t chunk_remaining = 0;
    uint64_t chunk_line_value = 0;
    uint32_t chunk_line_bytes = 0;
    uint32_t trailer_bytes_seen = 0;
    bool gap_seen = false;
    bool ended = false;
    bool alignment_lost = false;
};

struct NpmHttp1Transaction {
    uint64_t entity_instance_id = 0;
    uint64_t session_id = 0;
    NpmPacketDirection request_direction = NpmPacketDirection::kAToB;
    NpmHttp1MessageHead request;
    uint64_t fifo_position = 0;
    std::optional<int64_t> deadline_ns;
    uint32_t informational_count = 0;
};

enum class NpmHttp1ConfigError : uint8_t {
    kNone = 0,
    kMissing,
    kInvalidType,
    kInvalidRange,
    kDuplicateField,
    kUnknownField,
    kAllocationFailed,
};

struct NpmHttp1ConfigStatus {
    NpmHttp1ConfigError error = NpmHttp1ConfigError::kNone;
    std::string path;
};

/** Parses one borrowed parameters.http1 object. Replaces output only on success. */
NpmHttp1ConfigStatus ParseNpmHttp1Config(std::string_view json, NpmHttp1Config* output);
NpmEntityDescriptor NpmHttp1TransactionEntityDescriptor(packet::AddressFamily family);
NpmModulePlan NpmHttp1ModulePlan(const NpmHttp1Config& config);

}  // namespace flowsql::npm

#endif  // FLOWSQL_NPM_HTTP1_CONTRACT_H_
