// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef FLOWSQL_NPM_HTTP1_FRAMER_H_
#define FLOWSQL_NPM_HTTP1_FRAMER_H_

#include <framework/interfaces/iflow_http_request.h>
#include "npm_http1_contract.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace flowsql::npm {

enum class NpmHttp1FramerError : uint8_t {
    kNone,
    kMidstream,
    kGap,
    kMalformed,
    kUnsupported,
    kHeaderLimit,
    kIncomplete,
    kInvalidOutput,
    kAllocationFailed,
    kConsumerFailed,
};

/** Header is emitted as soon as validated; body completion is a separate event with the same message ID. */
struct NpmHttp1FramedMessage {
    uint64_t message_id = 0;
    NpmHttp1MessageHead head;
    bool headers_complete = true;
    bool body_complete = false;
    NpmHttp1MessageMetrics metrics;
};

/** Response framing facts supplied by the future FIFO owner at each response header. */
struct NpmHttp1ResponseContext {
    bool request_is_head = false;
    bool request_is_connect = false;
};

/** One TCP direction. Borrowed input is consumed synchronously and never retained. */
class NpmHttp1Framer final {
 public:
    explicit NpmHttp1Framer(const NpmHttp1Config& config, IFlowHttpRequestMatcher* matcher = nullptr);

    /** response_context is consulted per response header. Optional drain consumes at most two emitted events
     * synchronously. */
    NpmHttp1FramerError Consume(NpmTcpStreamOrigin origin, std::string_view bytes,
                                std::optional<int64_t> captured_at_ns, std::vector<NpmHttp1FramedMessage>* messages,
                                const std::function<NpmHttp1ResponseContext()>& response_context = {},
                                const std::function<int()>& drain = {});
    NpmHttp1FramerError Consume(const NpmTcpStreamEvent& event, NpmTcpStreamOrigin origin,
                                std::vector<NpmHttp1FramedMessage>* messages,
                                const std::function<NpmHttp1ResponseContext()>& response_context = {},
                                const std::function<int()>& drain = {});
    NpmHttp1FramerError OnGap() noexcept;
    NpmHttp1FramerError OnEnd(NpmTcpStreamEndReason reason, std::vector<NpmHttp1FramedMessage>* messages) noexcept;
    void BindMatcher(IFlowHttpRequestMatcher* matcher) noexcept { matcher_ = matcher; }
    bool Disabled() const noexcept { return stage_ == Stage::kDisabled; }
    size_t RetainedBytes() const noexcept;
    uint64_t CurrentMessageId() const noexcept { return current_message_id_; }
    const NpmHttp1MessageMetrics& Metrics() const noexcept { return metrics_; }

 private:
    enum class Stage : uint8_t {
        kHeaders,
        kFixedBody,
        kChunkLine,
        kChunkBody,
        kChunkCr,
        kChunkLf,
        kTrailers,
        kCloseBody,
        kTunnel,
        kDisabled,
    };

    enum class HeaderStage : uint8_t { kWord, kTarget, kVersion, kStatus, kName, kValue, kLf, kEndLf };
    enum class HeaderKind : uint8_t { kIgnored, kText, kContentLength, kTransferEncoding };

    NpmHttp1FramerError ParseHeaders(const std::function<NpmHttp1ResponseContext()>& response_context,
                                     std::vector<NpmHttp1FramedMessage>* messages);
    NpmHttp1FramerError FinishMessage(std::vector<NpmHttp1FramedMessage>* messages);
    NpmHttp1FramerError AppendControlByte(char byte, std::string* target);
    NpmHttp1FramerError Fail(NpmHttp1FramerError error) noexcept;
    NpmHttp1FramerError ConsumeHeader(std::string_view bytes, size_t* index, std::optional<int64_t> time,
                                      const std::function<NpmHttp1ResponseContext()>& response_context,
                                      std::vector<NpmHttp1FramedMessage>* messages);
    void Observe(size_t count, bool header, bool body, std::optional<int64_t> time);
    void AppendText(NpmHttp1Field field, std::string_view bytes);
    void FinishText(NpmHttp1Field field, uint64_t trailing = 0);
    void AppendUri(std::string_view bytes);
    NpmHttp1FramerError FinishTarget();
    NpmHttp1FramerError StartField();
    NpmHttp1FramerError FinishField();
    void ResolveAuthority(std::string_view value, const char* source);
    void ResetHeader();

    uint32_t max_header_bytes_;
    uint32_t max_uri_bytes_;
    uint32_t max_uri_query_bytes_;
    uint32_t max_field_bytes_;
    bool save_uri_query_;
    bool extra_headers_;
    IFlowHttpRequestMatcher* matcher_;
    Stage stage_ = Stage::kHeaders;
    bool started_ = false;
    uint32_t control_bytes_seen_ = 0;
    uint64_t remaining_ = 0;
    uint64_t next_message_id_ = 1;
    uint64_t current_message_id_ = 0;
    bool stop_after_current_ = false;
    std::string line_;
    std::string scratch_;
    std::string target_prefix_;
    std::string target_authority_;
    uint64_t authority_length_ = 0;
    HeaderStage header_stage_ = HeaderStage::kWord;
    HeaderKind header_kind_ = HeaderKind::kIgnored;
    NpmHttp1Field header_field_ = NpmHttp1Field::kHost;
    uint32_t seen_fields_ = 0;
    bool long_name_ = false;
    bool query_seen_ = false;
    bool value_started_ = false;
    uint64_t trailing_ows_ = 0;
    uint64_t value_length_ = 0;
    uint64_t content_length_ = 0;
    bool content_length_seen_ = false;
    bool transfer_encoding_seen_ = false;
    bool transfer_encoding_supported_ = true;
    std::optional<uint64_t> path_begin_;
    NpmHttp1MessageMetrics metrics_;
    NpmHttp1MessageHead current_;
};

}  // namespace flowsql::npm

#endif  // FLOWSQL_NPM_HTTP1_FRAMER_H_
