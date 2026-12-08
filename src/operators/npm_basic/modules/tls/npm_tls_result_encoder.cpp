// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "npm_tls_result_encoder.h"
#include <operators/npm_basic/output/npm_family_address_builder.h>

#include "npm_tls_hello.h"

#include <arrow/api.h>
#include <arrow/util/utf8.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <new>
#include <string_view>
#include <vector>

namespace flowsql::npm {
namespace {

template <typename Builder, typename Value>
bool Append(Builder& builder, const Value& value) {
    return builder.Append(value).ok();
}

template <typename Builder, typename Value>
bool Append(Builder& builder, const std::optional<Value>& value) {
    return value ? builder.Append(*value).ok() : builder.AppendNull().ok();
}

bool ValidRow(const NpmTlsHandshakeResult& row) {
    const auto& handshake = row.handshake;
    if (!handshake.entity_instance_id || !handshake.session_id ||
        (handshake.client_direction != NpmPacketDirection::kAToB &&
         handshake.client_direction != NpmPacketDirection::kBToA) ||
        handshake.hello_retry_count > 1 || handshake.phase != NpmTlsHandshakePhase::kClosed)
        return false;
    if (row.outcome == NpmTlsOutcome::kFatalAlertObserved)
        return row.incomplete_reason == NpmTlsIncompleteReason::kNone && row.alert_level == 2 &&
               row.alert_description.has_value();
    return row.incomplete_reason != NpmTlsIncompleteReason::kNone && !row.alert_level && !row.alert_description;
}

class BuildCharge final {
 public:
    BuildCharge(const std::shared_ptr<INpmTaskBudget>& budget, uint64_t bytes) : budget_(budget), bytes_(bytes) {}
    bool Reserve() {
        reserved_ = budget_->Reserve(NpmBudgetCategory::kModuleState, bytes_) == NpmBudgetError::kNone;
        return reserved_;
    }
    ~BuildCharge() {
        if (reserved_) budget_->Release(NpmBudgetCategory::kModuleState, bytes_);
    }

 private:
    const std::shared_ptr<INpmTaskBudget>& budget_;
    uint64_t bytes_;
    bool reserved_ = false;
};

}  // namespace

template <typename Address>
int EmitNpmTlsHandshake(const NpmTlsFamilyResult<Address>& family_result, const std::shared_ptr<INpmTaskBudget>& budget,
                        INpmResultEmitter& emitter, arrow::MemoryPool* pool) {
    const auto& result = family_result.transaction;
    const auto& session = family_result;
    if (!budget || !ValidRow(result)) return EINVAL;
    const auto& handshake = result.handshake;
    const auto& client = handshake.first_client_hello;
    const auto& server = handshake.final_server_hello;
    const auto& cert = result.server_certificate;
    const uint64_t metadata_bytes = (result.ja3.text ? result.ja3.text->size() : 0) +
                                    (result.ja3s.text ? result.ja3s.text->size() : 0) +
                                    (cert.subject ? cert.subject->size() : 0) + (cert.issuer ? cert.issuer->size() : 0);
    BuildCharge charge(budget, 32 * 1024 + 4 * metadata_bytes + (client ? 2 * client->offered_alpn.size() * 255 : 0) +
                                   (server && server->selected_alpn ? 6 * server->selected_alpn->size() : 0));
    if (!charge.Reserve()) return ENOSPC;
    try {
        std::optional<std::string> alpn_json;
        if (client && !client->offered_alpn.empty()) {
            std::string json;
            const auto encoded = EncodeNpmTlsAlpnJson(client->offered_alpn, &json);
            if (encoded == NpmTlsHelloError::kAllocationFailed) return ENOMEM;
            if (encoded != NpmTlsHelloError::kNone) return EINVAL;
            alpn_json = std::move(json);
        }
        const std::optional<bool> offered_tls13 =
            client ? std::optional<bool>(std::find(client->offered_versions.begin(), client->offered_versions.end(),
                                                   0x0304) != client->offered_versions.end())
                   : std::nullopt;
        const std::optional<uint16_t> selected_version =
            server ? std::optional<uint16_t>(server->selected_version.value_or(server->legacy_version)) : std::nullopt;
        const std::optional<uint16_t> cipher = server ? server->cipher_suite : std::nullopt;
        std::optional<std::string> selected_alpn;
        if (server && selected_version != 0x0304 && server->selected_alpn) {
            std::string json;
            const auto encoded = EncodeNpmTlsAlpnJson({*server->selected_alpn}, &json);
            if (encoded == NpmTlsHelloError::kAllocationFailed) return ENOMEM;
            if (encoded != NpmTlsHelloError::kNone) return EINVAL;
            selected_alpn = json.substr(1, json.size() - 2);  // One JSON string, without the array brackets.
        }
        const std::optional<int64_t> client_at = client ? client->complete_at_ns : std::nullopt;
        const std::optional<int64_t> server_at = server ? server->complete_at_ns : std::nullopt;
        const std::optional<std::string_view> reason =
            result.incomplete_reason == NpmTlsIncompleteReason::kNone
                ? std::nullopt
                : std::optional<std::string_view>(NpmTlsIncompleteReasonName(result.incomplete_reason));
        if (!pool) pool = arrow::default_memory_pool();
        arrow::UInt64Builder entity_id(pool), revision(pool), session_id(pool), domain_id(pool);
        arrow::Int64Builder observed_at(pool), client_time(pool), server_time(pool), latency(pool);
        arrow::BooleanBuilder is_final(pool), offered13(pool);
        NpmAddressArrowBuilder<Address> a_ip(pool), b_ip(pool);
        arrow::StringBuilder outcome(pool), incomplete_reason(pool), sni(pool), alpn(pool), selected_protocol(pool);
        arrow::UInt16Builder a_port(pool), b_port(pool), version(pool), cipher_suite(pool);
        arrow::UInt8Builder retry_count(pool), direction(pool), alert_level(pool), alert_description(pool);
        arrow::UInt32Builder primary_label_id(pool);
        arrow::UInt16Builder client_hello_version(pool);
        arrow::UInt16Builder server_hello_version(pool);
        arrow::StringBuilder ja3(pool);
        arrow::StringBuilder ja3_status(pool);
        arrow::StringBuilder ja3_text(pool);
        arrow::StringBuilder ja3_text_status(pool);
        arrow::UInt32Builder ja3_text_length(pool);
        arrow::StringBuilder ja3s(pool);
        arrow::StringBuilder ja3s_status(pool);
        arrow::StringBuilder ja3s_text(pool);
        arrow::StringBuilder ja3s_text_status(pool);
        arrow::UInt32Builder ja3s_text_length(pool);
        arrow::StringBuilder server_certificate_status(pool);
        arrow::StringBuilder server_certificate_reason(pool);
        arrow::UInt32Builder server_certificate_message_bytes(pool);
        arrow::UInt16Builder server_certificate_count(pool);
        arrow::Int64Builder server_certificate_at_ns(pool);
        arrow::UInt32Builder server_leaf_der_bytes(pool);
        arrow::StringBuilder server_leaf_sha256(pool);
        arrow::StringBuilder server_leaf_subject(pool);
        arrow::StringBuilder server_leaf_subject_status(pool);
        arrow::StringBuilder server_leaf_issuer(pool);
        arrow::StringBuilder server_leaf_issuer_status(pool);
        arrow::Int64Builder server_leaf_not_before_unix_s(pool);
        arrow::Int64Builder server_leaf_not_after_unix_s(pool);
        arrow::StringBuilder server_leaf_validity_status(pool);
        const auto status = [](NpmTlsMetadataStatus value) {
            return std::string_view(NpmTlsMetadataStatusName(value));
        };
        if (!Append(entity_id, handshake.entity_instance_id) || !Append(revision, uint64_t{1}) ||
            !Append(observed_at, result.observed_at_ns) || !Append(is_final, true) ||
            !Append(session_id, result.handshake.session_id) || !Append(domain_id, session.observation_domain_id) ||
            !Append(a_ip, session.a_ip) || !Append(b_ip, session.b_ip) || !Append(a_port, session.a_port) ||
            !Append(b_port, session.b_port) || !Append(outcome, std::string_view(NpmTlsOutcomeName(result.outcome))) ||
            !Append(retry_count, handshake.hello_retry_count) || !Append(incomplete_reason, reason) ||
            !Append(direction, static_cast<uint8_t>(handshake.client_direction)) || !Append(client_time, client_at) ||
            !Append(server_time, server_at) || !Append(latency, result.server_hello_latency_ns) ||
            !Append(sni, client ? client->sni : std::nullopt) || !Append(alpn, alpn_json) ||
            !Append(offered13, offered_tls13) || !Append(version, selected_version) || !Append(cipher_suite, cipher) ||
            !Append(selected_protocol, selected_alpn) || !Append(alert_level, result.alert_level) ||
            !Append(alert_description, result.alert_description) ||
            !Append(primary_label_id, result.primary_label_id) ||
            !Append(client_hello_version, client ? std::optional<uint16_t>(client->legacy_version) : std::nullopt) ||
            !Append(server_hello_version, server ? std::optional<uint16_t>(server->legacy_version) : std::nullopt) ||
            !Append(ja3, result.ja3.digest) || !Append(ja3_status, status(result.ja3.status)) ||
            !Append(ja3_text, result.ja3.text) || !Append(ja3_text_status, status(result.ja3.text_status)) ||
            !Append(ja3_text_length, result.ja3.text_length) || !Append(ja3s, result.ja3s.digest) ||
            !Append(ja3s_status, status(result.ja3s.status)) || !Append(ja3s_text, result.ja3s.text) ||
            !Append(ja3s_text_status, status(result.ja3s.text_status)) ||
            !Append(ja3s_text_length, result.ja3s.text_length) ||
            !Append(server_certificate_status, status(cert.status)) ||
            !Append(server_certificate_reason, cert.reason) ||
            !Append(server_certificate_message_bytes, cert.message_bytes) ||
            !Append(server_certificate_count, cert.count) || !Append(server_certificate_at_ns, cert.complete_at_ns) ||
            !Append(server_leaf_der_bytes, cert.leaf_der_bytes) || !Append(server_leaf_sha256, cert.leaf_sha256) ||
            !Append(server_leaf_subject, cert.subject) ||
            !Append(server_leaf_subject_status, status(cert.subject_status)) ||
            !Append(server_leaf_issuer, cert.issuer) ||
            !Append(server_leaf_issuer_status, status(cert.issuer_status)) ||
            !Append(server_leaf_not_before_unix_s, cert.not_before_unix_s) ||
            !Append(server_leaf_not_after_unix_s, cert.not_after_unix_s) ||
            !Append(server_leaf_validity_status, status(cert.validity_status)))
            return ENOMEM;
        const std::array<arrow::ArrayBuilder*, 52> builders = {&entity_id,
                                                               &revision,
                                                               &observed_at,
                                                               &is_final,
                                                               &session_id,
                                                               &domain_id,
                                                               &a_ip,
                                                               &b_ip,
                                                               &a_port,
                                                               &b_port,
                                                               &outcome,
                                                               &retry_count,
                                                               &incomplete_reason,
                                                               &direction,
                                                               &client_time,
                                                               &server_time,
                                                               &latency,
                                                               &sni,
                                                               &alpn,
                                                               &offered13,
                                                               &version,
                                                               &cipher_suite,
                                                               &selected_protocol,
                                                               &alert_level,
                                                               &alert_description,
                                                               &primary_label_id,
                                                               &client_hello_version,
                                                               &server_hello_version,
                                                               &ja3,
                                                               &ja3_status,
                                                               &ja3_text,
                                                               &ja3_text_status,
                                                               &ja3_text_length,
                                                               &ja3s,
                                                               &ja3s_status,
                                                               &ja3s_text,
                                                               &ja3s_text_status,
                                                               &ja3s_text_length,
                                                               &server_certificate_status,
                                                               &server_certificate_reason,
                                                               &server_certificate_message_bytes,
                                                               &server_certificate_count,
                                                               &server_certificate_at_ns,
                                                               &server_leaf_der_bytes,
                                                               &server_leaf_sha256,
                                                               &server_leaf_subject,
                                                               &server_leaf_subject_status,
                                                               &server_leaf_issuer,
                                                               &server_leaf_issuer_status,
                                                               &server_leaf_not_before_unix_s,
                                                               &server_leaf_not_after_unix_s,
                                                               &server_leaf_validity_status};
        std::vector<std::shared_ptr<arrow::Array>> columns;
        columns.reserve(builders.size());
        for (auto* builder : builders) {
            std::shared_ptr<arrow::Array> column;
            const auto status = builder->Finish(&column);
            if (!status.ok()) return status.IsOutOfMemory() ? ENOMEM : EIO;
            columns.push_back(std::move(column));
        }
        auto batch = arrow::RecordBatch::Make(
            NpmTlsHandshakeEntityDescriptor(NpmAddressArrowBuilder<Address>::family).schema, 1, std::move(columns));
        return emitter.Emit(NpmTlsHandshakeEntityDescriptor(NpmAddressArrowBuilder<Address>::family).entity_id, *batch);
    } catch (const std::bad_alloc&) {
        return ENOMEM;
    }
}

template int EmitNpmTlsHandshake(const NpmTlsResult4&, const std::shared_ptr<INpmTaskBudget>&, INpmResultEmitter&,
                                 arrow::MemoryPool*);
template int EmitNpmTlsHandshake(const NpmTlsResult6&, const std::shared_ptr<INpmTaskBudget>&, INpmResultEmitter&,
                                 arrow::MemoryPool*);

}  // namespace flowsql::npm
