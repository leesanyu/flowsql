// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef FLOWSQL_NPM_HTTP1_TRANSACTIONS_H_
#define FLOWSQL_NPM_HTTP1_TRANSACTIONS_H_

#include <framework/interfaces/iflow_labeling.h>
#include "npm_http1_framer.h"

#include <array>
#include <deque>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace flowsql::npm {

enum class NpmHttp1Outcome : uint8_t { kMatched, kRequestOnly, kResponseOnly, kIncomplete };
enum class NpmHttp1IncompleteReason : uint8_t {
    kNone,
    kNoPendingRequest,
    kResponseNotObservedByDeadline,
    kPipelineAlignmentLost,
    kRequestPathGap,
    kResponsePathGap,
    kCaptureTruncation,
    kFramingUnsupported,
    kHeaderLimitExceeded,
    kMalformedResponse,
    kResponseStreamEnd,
    kSessionEnd,
};

const char* NpmHttp1OutcomeName(NpmHttp1Outcome outcome) noexcept;
const char* NpmHttp1IncompleteReasonName(NpmHttp1IncompleteReason reason) noexcept;

/** Owned transaction facts. The later result encoder supplies normalized endpoint columns. */
struct NpmHttp1TransactionResult {
    uint64_t entity_instance_id = 0;
    uint64_t session_id = 0;
    uint32_t primary_label_id = 0;
    NpmHttp1Outcome outcome = NpmHttp1Outcome::kRequestOnly;
    NpmHttp1IncompleteReason incomplete_reason = NpmHttp1IncompleteReason::kNone;
    int64_t observed_at_ns = 0;
    std::optional<NpmPacketDirection> request_direction;
    std::optional<NpmPacketDirection> response_direction;
    std::optional<NpmHttp1MessageHead> request;
    std::optional<NpmHttp1MessageHead> response;
    std::optional<int64_t> latency_ns;
    uint32_t informational_count = 0;
    uint64_t informational_bytes = 0;
};

/** Task-private FIFO tracker; successful calls append rows, errors abort the enclosing task. */
class NpmHttp1TransactionTracker final {
 public:
    explicit NpmHttp1TransactionTracker(NpmHttp1Config config, std::shared_ptr<INpmTaskBudget> budget = {})
        : config_(std::move(config)), budget_(std::move(budget)) {}
    ~NpmHttp1TransactionTracker() { Abort(); }

    int BindLabeling(IFlowLabelMatcher* matcher);
    int OnStreamEvent(uint64_t session_id, uint32_t primary_label_id, NpmPacketDirection direction,
                      NpmTcpStreamOrigin origin, const NpmTcpStreamEvent& event, int64_t observed_at_ns,
                      std::vector<NpmHttp1TransactionResult>* results);
    int OnCaptureWatermark(std::optional<int64_t> watermark_ns, std::vector<NpmHttp1TransactionResult>* results);
    std::optional<int64_t> NextEventDeadlineNs() const noexcept;
    int OnSessionEnd(uint64_t session_id, NpmSessionEndReason reason, int64_t observed_at_ns,
                     std::vector<NpmHttp1TransactionResult>* results);
    void Abort() noexcept;
    void ReleaseResults(std::vector<NpmHttp1TransactionResult>* results) noexcept;
    size_t ActiveSessions() const noexcept { return sessions_.size(); }

 private:
    struct Pending {
        uint64_t entity_instance_id = 0;
        uint64_t request_message_id = 0;
        NpmHttp1MessageHead request;
        bool request_body_complete = false;
        std::optional<int64_t> deadline_ns;
        uint32_t informational_count = 0;
        uint64_t informational_bytes = 0;
        uint64_t response_message_id = 0;
        std::optional<NpmHttp1MessageHead> response;
        bool response_body_complete = false;
    };
    struct Orphan {
        uint64_t entity_instance_id = 0;
        uint64_t message_id = 0;
        NpmHttp1MessageHead response;
        bool body_complete = false;
    };
    struct CursorRelease {
        void operator()(IFlowHttpRequestMatcher* cursor) const noexcept {
            if (cursor) cursor->Release();
        }
    };
    using Cursor = std::unique_ptr<IFlowHttpRequestMatcher, CursorRelease>;
    struct Session {
        explicit Session(const NpmHttp1Config& config) : framers{NpmHttp1Framer(config), NpmHttp1Framer(config)} {}
        std::array<Cursor, 2> matchers;
        std::array<NpmHttp1Framer, 2> framers;
        uint32_t primary_label_id = 0;
        std::optional<NpmPacketDirection> request_direction;
        std::deque<Pending> pending;
        std::optional<Orphan> orphan;
        bool sealed = false;
        bool seal_after_tunnel = false;
        uint64_t reserved_bytes = 0;
    };

    int ProcessMessages(uint64_t session_id, Session* session, NpmPacketDirection direction,
                        std::vector<NpmHttp1FramedMessage>& messages, int64_t observed_at_ns,
                        std::vector<NpmHttp1TransactionResult>* results);
    int EmitReady(uint64_t session_id, Session* session, int64_t observed_at_ns,
                  std::vector<NpmHttp1TransactionResult>* results);
    void Seal(uint64_t session_id, Session* session, NpmHttp1IncompleteReason first_reason,
              NpmHttp1IncompleteReason later_reason, int64_t observed_at_ns,
              std::vector<NpmHttp1TransactionResult>* results);
    NpmHttp1ResponseContext ResponseContext(const Session& session,
                                            const std::vector<NpmHttp1FramedMessage>& messages) const;
    uint64_t NextId() noexcept;
    bool Reserve(uint64_t bytes);
    void Release(uint64_t bytes) noexcept;
    uint64_t SessionCharge() const noexcept;
    uint64_t PendingCharge() const noexcept;
    uint64_t EventCharge() const noexcept;
    uint64_t HeadCharge() const noexcept;
    void UpdateMetrics(Session* session, NpmPacketDirection direction);

    NpmHttp1Config config_;
    IFlowLabelMatcher* matcher_ = nullptr;
    uint64_t cursor_bytes_ = 0;
    std::shared_ptr<INpmTaskBudget> budget_;
    std::map<uint64_t, Session> sessions_;
    uint64_t next_id_ = 1;
    std::optional<int64_t> watermark_ns_;
    bool aborted_ = false;
    uint64_t result_charges_ = 0;
};

}  // namespace flowsql::npm

#endif  // FLOWSQL_NPM_HTTP1_TRANSACTIONS_H_
