// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "npm_http1_contract.h"
#include <operators/npm_basic/npm_family_result_contract.h>

#include <arrow/api.h>
#include <rapidjson/document.h>

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

namespace flowsql::npm {
namespace {

NpmHttp1ConfigStatus Fail(NpmHttp1ConfigError error, std::string path) { return {error, std::move(path)}; }

const rapidjson::Value* Find(const rapidjson::Value& object, const char* name) {
    const auto member = object.FindMember(name);
    return member == object.MemberEnd() ? nullptr : &member->value;
}

}  // namespace

NpmHttp1ConfigStatus ParseNpmHttp1Config(std::string_view json, NpmHttp1Config* output) {
    if (!output) return Fail(NpmHttp1ConfigError::kInvalidType, "/http1");
    if (json.empty()) return Fail(NpmHttp1ConfigError::kMissing, "/http1");
    try {
        rapidjson::Document document;
        document.Parse<rapidjson::kParseValidateEncodingFlag>(json.data(), json.size());
        if (document.HasParseError() || !document.IsObject()) {
            return Fail(NpmHttp1ConfigError::kInvalidType, "/http1");
        }
        for (auto member = document.MemberBegin(); member != document.MemberEnd(); ++member) {
            const std::string_view name(member->name.GetString(), member->name.GetStringLength());
            const std::string path = "/http1/" + std::string(name);
            for (auto previous = document.MemberBegin(); previous != member; ++previous) {
                if (name == std::string_view(previous->name.GetString(), previous->name.GetStringLength())) {
                    return Fail(NpmHttp1ConfigError::kDuplicateField, path);
                }
            }
            if (name != "primary_label_ids" && name != "response_timeout_ns" && name != "max_pending_per_session" &&
                name != "max_header_bytes" && name != "save_uri_query" && name != "request_labeling" &&
                name != "extra_headers" && name != "max_uri_bytes" && name != "max_uri_query_bytes" &&
                name != "max_field_bytes") {
                return Fail(NpmHttp1ConfigError::kUnknownField, path);
            }
        }

        NpmHttp1Config next;
        const rapidjson::Value* labels = Find(document, "primary_label_ids");
        if (!labels) return Fail(NpmHttp1ConfigError::kMissing, "/http1/primary_label_ids");
        if (!labels->IsArray()) return Fail(NpmHttp1ConfigError::kInvalidType, "/http1/primary_label_ids");
        if (labels->Empty() || labels->Size() > kNpmHttp1MaxPrimaryLabels) {
            return Fail(NpmHttp1ConfigError::kInvalidRange, "/http1/primary_label_ids");
        }
        next.primary_label_ids.reserve(labels->Size());
        for (rapidjson::SizeType index = 0; index < labels->Size(); ++index) {
            const auto& label = (*labels)[index];
            const std::string path = "/http1/primary_label_ids/" + std::to_string(index);
            if (!label.IsUint64()) return Fail(NpmHttp1ConfigError::kInvalidType, path);
            if (label.GetUint64() == 0 || label.GetUint64() > std::numeric_limits<uint32_t>::max() ||
                std::find(next.primary_label_ids.begin(), next.primary_label_ids.end(), label.GetUint64()) !=
                    next.primary_label_ids.end()) {
                return Fail(NpmHttp1ConfigError::kInvalidRange, path);
            }
            next.primary_label_ids.push_back(static_cast<uint32_t>(label.GetUint64()));
        }
        if (const auto* timeout = Find(document, "response_timeout_ns")) {
            if (!timeout->IsInt64()) return Fail(NpmHttp1ConfigError::kInvalidType, "/http1/response_timeout_ns");
            next.response_timeout_ns = timeout->GetInt64();
            if (next.response_timeout_ns < kNpmHttp1MinResponseTimeoutNs ||
                next.response_timeout_ns > kNpmHttp1MaxResponseTimeoutNs) {
                return Fail(NpmHttp1ConfigError::kInvalidRange, "/http1/response_timeout_ns");
            }
        }
        if (const auto* pending = Find(document, "max_pending_per_session")) {
            if (!pending->IsUint64()) {
                return Fail(NpmHttp1ConfigError::kInvalidType, "/http1/max_pending_per_session");
            }
            if (pending->GetUint64() == 0 || pending->GetUint64() > kNpmHttp1MaxPendingPerSession) {
                return Fail(NpmHttp1ConfigError::kInvalidRange, "/http1/max_pending_per_session");
            }
            next.max_pending_per_session = static_cast<uint32_t>(pending->GetUint64());
        }
        if (const auto* header = Find(document, "max_header_bytes")) {
            if (!header->IsUint64()) return Fail(NpmHttp1ConfigError::kInvalidType, "/http1/max_header_bytes");
            if (header->GetUint64() < kNpmHttp1MinHeaderBytes || header->GetUint64() > kNpmHttp1MaxHeaderBytes) {
                return Fail(NpmHttp1ConfigError::kInvalidRange, "/http1/max_header_bytes");
            }
            next.max_header_bytes = static_cast<uint32_t>(header->GetUint64());
        }
        for (const auto& [name, member] : {std::pair{"save_uri_query", &NpmHttp1Config::save_uri_query},
                                           std::pair{"request_labeling", &NpmHttp1Config::request_labeling},
                                           std::pair{"extra_headers", &NpmHttp1Config::extra_headers}}) {
            if (const auto* value = Find(document, name)) {
                if (!value->IsBool()) return Fail(NpmHttp1ConfigError::kInvalidType, "/http1/" + std::string(name));
                next.*member = value->GetBool();
            }
        }
        for (const auto& [name, member] : {std::pair{"max_uri_bytes", &NpmHttp1Config::max_uri_bytes},
                                           std::pair{"max_uri_query_bytes", &NpmHttp1Config::max_uri_query_bytes},
                                           std::pair{"max_field_bytes", &NpmHttp1Config::max_field_bytes}}) {
            if (const auto* value = Find(document, name)) {
                const std::string path = "/http1/" + std::string(name);
                if (!value->IsUint64()) return Fail(NpmHttp1ConfigError::kInvalidType, path);
                if (value->GetUint64() == 0 || value->GetUint64() > 65536)
                    return Fail(NpmHttp1ConfigError::kInvalidRange, path);
                next.*member = static_cast<uint32_t>(value->GetUint64());
            }
        }
        *output = std::move(next);
        return {};
    } catch (const std::bad_alloc&) {
        return Fail(NpmHttp1ConfigError::kAllocationFailed, "/http1");
    }
}

NpmEntityDescriptor NpmHttp1TransactionEntityDescriptor(packet::AddressFamily family) {
    static const auto v4 = NpmFamilyEntityDescriptor(NpmFamilyEntityKind::kHttp1, packet::AddressFamily::kIPv4);
    static const auto v6 = NpmFamilyEntityDescriptor(NpmFamilyEntityKind::kHttp1, packet::AddressFamily::kIPv6);
    return family == packet::AddressFamily::kIPv4 ? v4 : v6;
}

NpmModulePlan NpmHttp1ModulePlan(const NpmHttp1Config& config) {
    NpmModulePlan plan;
    plan.module_id = "http1";
    plan.input_mask = static_cast<uint8_t>(NpmInputKind::kTcpPacket);
    plan.requires_labeling = true;
    plan.requires_tcp_stream = true;
    plan.primary_label_ids = config.primary_label_ids;
    plan.entities = {NpmHttp1TransactionEntityDescriptor(packet::AddressFamily::kIPv4),
                     NpmHttp1TransactionEntityDescriptor(packet::AddressFamily::kIPv6)};
    return plan;
}

}  // namespace flowsql::npm
