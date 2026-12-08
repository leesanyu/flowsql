// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "npm_tls_framer.h"

#include <algorithm>
#include <new>
#include <string_view>
#include <utility>

namespace flowsql::npm {
namespace {

using Error = NpmTlsFramerError;

void MarkTime(std::optional<int64_t> capture, bool* known, std::optional<int64_t>* maximum) {
    if (!capture) {
        *known = false;
    } else if (!*maximum || *capture > **maximum) {
        *maximum = *capture;
    }
}

NpmTlsFramedKind RecordKind(uint8_t type) {
    if (type == 20) return NpmTlsFramedKind::kChangeCipherSpec;
    if (type == 21) return NpmTlsFramedKind::kAlert;
    return NpmTlsFramedKind::kApplicationData;
}

}  // namespace

NpmTlsFramer::NpmTlsFramer(NpmTlsConfig config) : config_(std::move(config)) {
    fingerprint_status_.fill(config_.fingerprints ? NpmTlsMetadataStatus::kNotObserved
                                                  : NpmTlsMetadataStatus::kDisabled);
    if (!config_.extract_server_certificate) certificate_facts_.status = NpmTlsMetadataStatus::kDisabled;
}

size_t NpmTlsFramer::RetainedBytes() const noexcept {
    return directions_[0].framing.hello_bytes.size() + directions_[1].framing.hello_bytes.size() +
           (certificate_ ? certificate_->RetainedBytes() : 0);
}

NpmTlsFramerError NpmTlsFramer::Fail(NpmTlsFramerError error) noexcept {
    closed_ = true;
    for (auto& status : fingerprint_status_) {
        if (status == NpmTlsMetadataStatus::kIncomplete) {
            if (error == Error::kMalformedHello)
                status = NpmTlsMetadataStatus::kMalformed;
            else if (error == Error::kHelloLimit)
                status = NpmTlsMetadataStatus::kLimitExceeded;
        }
    }
    for (auto& direction : directions_) {
        direction.framing.hello_bytes.clear();
        direction.disabled = true;
    }
    return error;
}

NpmTlsFramerError NpmTlsFramer::NoCandidate(Direction* direction, NpmTlsFramerError error) noexcept {
    direction->disabled = true;
    direction->framing.hello_bytes.clear();
    if (directions_[0].disabled && directions_[1].disabled) closed_ = true;
    return error;
}

NpmTlsFramerError NpmTlsFramer::FinishMessage(Direction* direction, NpmPacketDirection packet_direction,
                                              std::vector<NpmTlsFramedEvent>* output) {
    NpmTlsFramedEvent event;
    event.direction = packet_direction;
    event.message_type = direction->message_type;
    event.first_byte_at_ns = direction->message_first_at_ns;
    event.complete_at_ns = direction->message_times_known ? direction->message_max_at_ns : std::nullopt;
    if (direction->message_type == 1 || direction->message_type == 2) {
        NpmTlsHelloFacts facts;
        const auto error = ParseNpmTlsHello(direction->message_type, direction->framing.hello_bytes,
                                            event.complete_at_ns, config_, &facts);
        if (error == NpmTlsHelloError::kLimit) return Fail(Error::kHelloLimit);
        if (error == NpmTlsHelloError::kAllocationFailed || error == NpmTlsHelloError::kCryptoUnavailable)
            return Fail(Error::kAllocationFailed);
        if (error != NpmTlsHelloError::kNone) return Fail(Error::kMalformedHello);
        event.kind = direction->message_type == 1 ? NpmTlsFramedKind::kClientHello : NpmTlsFramedKind::kServerHello;
        auto& status = fingerprint_status_[static_cast<uint8_t>(packet_direction)];
        if (status != NpmTlsMetadataStatus::kComplete) status = facts.fingerprint.status;
        if (packet_direction != client_direction_ && !facts.hello_retry_request && facts.legacy_version == 0x0303) {
            tls12_certificate_window_ = !facts.selected_version || facts.selected_version == 0x0303;
            if (config_.extract_server_certificate) {
                if (facts.selected_version == 0x0304)
                    certificate_facts_.status = NpmTlsMetadataStatus::kEncrypted;
                else if (facts.server_certificate_type != 0) {
                    certificate_facts_.status = NpmTlsMetadataStatus::kUnsupportedType;
                    certificate_facts_.reason = "unsupported_certificate_type";
                }
            }
        }
        event.hello = std::move(facts);
    } else {
        if (direction->message_type == 11 && packet_direction != client_direction_ && certificate_) {
            const auto error = certificate_->Finish(event.complete_at_ns);
            if (error != NpmTlsCertificateError::kNone) return Fail(Error::kAllocationFailed);
        }
        event.kind = NpmTlsFramedKind::kOtherHandshake;
    }
    output->push_back(std::move(event));
    direction->framing.handshake_header_bytes = 0;
    direction->framing.handshake_remaining = 0;
    direction->framing.hello_bytes.clear();
    direction->message_type = 0;
    direction->message_first_at_ns.reset();
    direction->message_max_at_ns.reset();
    direction->message_times_known = true;
    return Error::kNone;
}

NpmTlsFramerError NpmTlsFramer::FinishRecord(Direction* direction, NpmPacketDirection packet_direction,
                                             std::vector<NpmTlsFramedEvent>* output) {
    if (direction->record_type != 22) {
        if (direction->record_type == 20 ||
            (direction->record_type == 21 && direction->record_length == 2 && direction->control_bytes[0] == 2))
            tls12_certificate_window_ = false;
        NpmTlsFramedEvent event;
        event.direction = packet_direction;
        event.kind = RecordKind(direction->record_type);
        event.record_length = direction->record_length;
        event.control_bytes = direction->control_bytes;
        event.complete_at_ns = direction->record_times_known ? direction->record_max_at_ns : std::nullopt;
        output->push_back(std::move(event));
    }
    direction->framing.record_header_bytes = 0;
    direction->framing.record_remaining = 0;
    direction->record_type = 0;
    direction->record_length = 0;
    direction->control_bytes_seen = 0;
    direction->control_bytes = {};
    direction->record_times_known = true;
    direction->record_max_at_ns.reset();
    return Error::kNone;
}

NpmTlsFramerError NpmTlsFramer::ConsumeData(Direction* direction, NpmPacketDirection packet_direction,
                                            const NpmTcpStreamEvent& event, std::vector<NpmTlsFramedEvent>* output) {
    const auto* bytes = event.bytes.data;
    const size_t length = event.bytes.size;
    size_t offset = 0;
    while (offset < length) {
        auto& framing = direction->framing;
        if (framing.record_header_bytes < framing.record_header.size() && framing.record_remaining == 0) {
            const size_t take =
                std::min<size_t>(framing.record_header.size() - framing.record_header_bytes, length - offset);
            for (size_t index = 0; index < take; ++index) {
                framing.record_header[framing.record_header_bytes++] = bytes[offset++];
            }
            MarkTime(event.captured_at_ns, &direction->record_times_known, &direction->record_max_at_ns);
            if (framing.record_header_bytes < framing.record_header.size()) break;
            const uint8_t type = framing.record_header[0];
            const uint8_t major = framing.record_header[1];
            const uint8_t minor = framing.record_header[2];
            const uint16_t record_length = (framing.record_header[3] << 8) | framing.record_header[4];
            if (type < 20 || type > 23 || major != 3 || minor < 1 || minor > 3 || record_length == 0 ||
                record_length > 18432) {
                return candidate_ ? Fail(Error::kMalformedRecord) : NoCandidate(direction, Error::kNotTls);
            }
            if (!candidate_ && type != 22) return NoCandidate(direction, Error::kNotTls);
            if (type != 22 && (framing.handshake_header_bytes != 0 || framing.handshake_remaining != 0)) {
                return candidate_ ? Fail(Error::kUnsupportedFraming) : NoCandidate(direction, Error::kNotTls);
            }
            framing.first_record_checked = true;
            direction->record_type = type;
            direction->record_length = record_length;
            framing.record_remaining = record_length;
            continue;
        }
        const size_t record_take = std::min<size_t>(framing.record_remaining, length - offset);
        if (direction->record_type != 22) {
            const size_t captured = std::min<size_t>(record_take, 2 - direction->control_bytes_seen);
            for (size_t index = 0; index < captured; ++index) {
                direction->control_bytes[direction->control_bytes_seen++] = bytes[offset + index];
            }
            MarkTime(event.captured_at_ns, &direction->record_times_known, &direction->record_max_at_ns);
            offset += record_take;
            framing.record_remaining -= record_take;
        } else {
            size_t available = record_take;
            while (available > 0) {
                if (framing.handshake_header_bytes < framing.handshake_header.size() &&
                    framing.handshake_remaining == 0) {
                    if (framing.handshake_header_bytes == 0) {
                        direction->message_first_at_ns = event.captured_at_ns;
                        direction->message_times_known = true;
                        direction->message_max_at_ns.reset();
                    }
                    const size_t take =
                        std::min<size_t>(framing.handshake_header.size() - framing.handshake_header_bytes, available);
                    for (size_t index = 0; index < take; ++index) {
                        framing.handshake_header[framing.handshake_header_bytes++] = bytes[offset++];
                    }
                    available -= take;
                    framing.record_remaining -= take;
                    MarkTime(event.captured_at_ns, &direction->message_times_known, &direction->message_max_at_ns);
                    if (framing.handshake_header_bytes < framing.handshake_header.size()) continue;
                    direction->message_type = framing.handshake_header[0];
                    framing.handshake_remaining = (framing.handshake_header[1] << 16) |
                                                  (framing.handshake_header[2] << 8) | framing.handshake_header[3];
                    if (!candidate_) {
                        if (direction->first_message_seen || direction->message_type != 1) {
                            return NoCandidate(direction, Error::kNotTls);
                        }
                        candidate_ = true;
                        client_direction_ = packet_direction;
                        first_client_byte_at_ns_ = direction->message_first_at_ns;
                    }
                    direction->first_message_seen = true;
                    if ((direction->message_type == 1 || direction->message_type == 2) && config_.fingerprints) {
                        auto& status = fingerprint_status_[static_cast<uint8_t>(packet_direction)];
                        if (status != NpmTlsMetadataStatus::kComplete) status = NpmTlsMetadataStatus::kIncomplete;
                    }
                    if (direction->message_type == 11 && packet_direction != client_direction_ &&
                        tls12_certificate_window_ && config_.extract_server_certificate) {
                        if (server_certificate_started_) return Fail(Error::kUnsupportedFraming);
                        server_certificate_started_ = true;
                        if (certificate_facts_.status != NpmTlsMetadataStatus::kUnsupportedType) {
                            certificate_.emplace(config_);
                            certificate_->Begin(framing.handshake_remaining);
                        }
                    }
                    if ((direction->message_type == 1 || direction->message_type == 2) &&
                        framing.handshake_remaining >
                            config_.max_hello_bytes - std::min<uint32_t>(config_.max_hello_bytes, 4)) {
                        return Fail(Error::kHelloLimit);
                    }
                    if (framing.handshake_remaining == 0) {
                        const auto error = FinishMessage(direction, packet_direction, output);
                        if (error != Error::kNone) return error;
                    }
                    continue;
                }
                const size_t take = std::min<size_t>(framing.handshake_remaining, available);
                if (direction->message_type == 1 || direction->message_type == 2) {
                    framing.hello_bytes.append(reinterpret_cast<const char*>(bytes + offset), take);
                }
                if (direction->message_type == 11 && packet_direction != client_direction_ && certificate_) {
                    const auto error = certificate_->Append({reinterpret_cast<const char*>(bytes + offset), take});
                    if (error != NpmTlsCertificateError::kNone) return Fail(Error::kAllocationFailed);
                }
                MarkTime(event.captured_at_ns, &direction->message_times_known, &direction->message_max_at_ns);
                offset += take;
                available -= take;
                framing.record_remaining -= take;
                framing.handshake_remaining -= take;
                if (framing.handshake_remaining == 0) {
                    const auto error = FinishMessage(direction, packet_direction, output);
                    if (error != Error::kNone) return error;
                }
            }
        }
        if (framing.record_remaining == 0) {
            const auto error = FinishRecord(direction, packet_direction, output);
            if (error != Error::kNone) return error;
        }
    }
    return Error::kNone;
}

NpmTlsFramerError NpmTlsFramer::Consume(const NpmTcpStreamContext& context, const NpmTcpStreamEvent& event,
                                        std::vector<NpmTlsFramedEvent>* output) {
    if (output == nullptr) return Error::kInvalidInput;
    if (closed_) return Error::kNone;
    const auto direction_index = static_cast<uint8_t>(context.direction);
    if (direction_index > 1) return Error::kInvalidInput;
    auto* direction = &directions_[direction_index];
    if (direction->disabled) return Error::kNone;
    if (context.origin != NpmTcpStreamOrigin::kSyn) {
        return candidate_ ? Fail(Error::kUnsupportedFraming) : NoCandidate(direction, Error::kMidstream);
    }
    if (event.begin != direction->next_offset || event.end < event.begin) {
        return candidate_ ? Fail(Error::kUnsupportedFraming) : NoCandidate(direction, Error::kNotTls);
    }
    if (event.kind == NpmTcpStreamEventKind::kGap) {
        direction->framing.gap_seen = true;
        direction->next_offset = event.end;
        const auto error = event.includes_capture_truncation ? Error::kCaptureTruncation : Error::kGap;
        return candidate_ ? Fail(error) : NoCandidate(direction, Error::kNotTls);
    }
    if (event.kind == NpmTcpStreamEventKind::kEnd) {
        direction->framing.ended = true;
        const auto& framing = direction->framing;
        if (candidate_ && (framing.record_header_bytes != 0 || framing.record_remaining != 0 ||
                           framing.handshake_header_bytes != 0 || framing.handshake_remaining != 0)) {
            return Fail(Error::kIncomplete);
        }
        direction->disabled = true;
        if (!candidate_ && directions_[0].disabled && directions_[1].disabled) closed_ = true;
        return Error::kNone;
    }
    if (event.kind != NpmTcpStreamEventKind::kData || event.bytes.empty() ||
        event.end - event.begin != event.bytes.size) {
        return Error::kInvalidInput;
    }
    direction->next_offset = event.end;
    try {
        return ConsumeData(direction, context.direction, event, output);
    } catch (const std::bad_alloc&) {
        return Fail(Error::kAllocationFailed);
    }
}

}  // namespace flowsql::npm
