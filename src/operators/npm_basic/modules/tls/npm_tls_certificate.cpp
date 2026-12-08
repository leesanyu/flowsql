// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "npm_tls_certificate.h"

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/x509.h>

#include <algorithm>
#include <cassert>
#include <ctime>
#include <memory>
#include <new>

namespace flowsql::npm {
namespace {
using Status = NpmTlsMetadataStatus;
using Error = NpmTlsCertificateError;

struct NameSink {
    std::string text;
    uint32_t limit;
    bool too_long = false;
    bool allocation_failed = false;
};

int WriteName(BIO* bio, const char* bytes, int length) {
    auto& sink = *static_cast<NameSink*>(BIO_get_data(bio));
    if (length <= 0) return length;
    if (!sink.too_long && !sink.allocation_failed) {
        if (static_cast<size_t>(length) > sink.limit - sink.text.size()) {
            sink.too_long = true;
            std::string{}.swap(sink.text);
        } else {
            try {
                sink.text.append(bytes, static_cast<size_t>(length));
            } catch (const std::bad_alloc&) {
                sink.allocation_failed = true;
                return -1;
            }
        }
    }
    return sink.allocation_failed ? -1 : length;
}
long NameControl(BIO*, int command, long, void*) { return command == BIO_CTRL_FLUSH ? 1 : 0; }
int NameCreate(BIO* bio) {
    BIO_set_init(bio, 1);
    return 1;
}

Error Name(X509_NAME* name, uint32_t limit, std::optional<std::string>* text, Status* status) {
    using Method = std::unique_ptr<BIO_METHOD, decltype(&BIO_meth_free)>;
    static const Method method(
        [] {
            BIO_METHOD* result = BIO_meth_new(BIO_TYPE_SOURCE_SINK, "flowsql_tls_bounded_name");
            if (result && (!BIO_meth_set_write(result, WriteName) || !BIO_meth_set_ctrl(result, NameControl) ||
                           !BIO_meth_set_create(result, NameCreate))) {
                BIO_meth_free(result);
                return static_cast<BIO_METHOD*>(nullptr);
            }
            return result;
        }(),
        BIO_meth_free);
    if (!method) return Error::kAllocationFailed;
    NameSink sink{{}, limit};
    std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new(method.get()), BIO_free);
    if (!bio) return Error::kAllocationFailed;
    BIO_set_data(bio.get(), &sink);
    const auto written = X509_NAME_print_ex(bio.get(), name, 0, XN_FLAG_RFC2253);
    if (sink.allocation_failed) return Error::kAllocationFailed;
    if (written < 0) return Error::kCryptoUnavailable;
    *status = sink.too_long ? Status::kTooLong : Status::kComplete;
    if (!sink.too_long) *text = std::move(sink.text);
    return Error::kNone;
}

// Civil date arithmetic avoids time_t/local-time limits and supports the full X.509 date range.
int64_t UnixSeconds(const tm& time) {
    int64_t year = time.tm_year + 1900;
    const unsigned month = static_cast<unsigned>(time.tm_mon + 1);
    year -= month <= 2;
    const int64_t era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + time.tm_mday - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return ((era * 146097 + doe - 719468) * 24 + time.tm_hour) * 3600 + time.tm_min * 60 + time.tm_sec;
}

Error ParseLeaf(std::string_view der, const NpmTlsConfig& config, NpmTlsCertificateFacts* facts, bool* valid) {
    *valid = false;
    ERR_clear_error();
    const auto* begin = reinterpret_cast<const unsigned char*>(der.data());
    const auto* cursor = begin;
    std::unique_ptr<X509, decltype(&X509_free)> certificate(d2i_X509(nullptr, &cursor, static_cast<long>(der.size())),
                                                            X509_free);
    if (!certificate) {
        const auto error = ERR_peek_last_error();
        return ERR_GET_REASON(error) == ERR_R_MALLOC_FAILURE ? Error::kAllocationFailed : Error::kNone;
    }
    if (cursor != begin + der.size()) return Error::kNone;
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    if (EVP_Digest(der.data(), der.size(), digest, &length, EVP_sha256(), nullptr) != 1 || length != 32)
        return Error::kCryptoUnavailable;
    constexpr char hex[] = "0123456789abcdef";
    std::string hash(64, '0');
    for (unsigned i = 0; i < length; ++i) {
        hash[2 * i] = hex[digest[i] >> 4];
        hash[2 * i + 1] = hex[digest[i] & 15];
    }
    facts->leaf_sha256 = std::move(hash);
    auto error = Name(X509_get_subject_name(certificate.get()), config.max_certificate_field_bytes, &facts->subject,
                      &facts->subject_status);
    if (error != Error::kNone) return error;
    error = Name(X509_get_issuer_name(certificate.get()), config.max_certificate_field_bytes, &facts->issuer,
                 &facts->issuer_status);
    if (error != Error::kNone) return error;
    tm before{}, after{};
    facts->validity_status = Status::kInvalid;
    if (ASN1_TIME_to_tm(X509_get0_notBefore(certificate.get()), &before) == 1 &&
        ASN1_TIME_to_tm(X509_get0_notAfter(certificate.get()), &after) == 1) {
        const int64_t first = UnixSeconds(before), last = UnixSeconds(after);
        if (first <= last) {
            facts->not_before_unix_s = first;
            facts->not_after_unix_s = last;
            facts->validity_status = Status::kComplete;
        }
    }
    *valid = true;
    return Error::kNone;
}
}  // namespace

void NpmTlsCertificateParser::Fail(Status status, const char* reason) {
    facts_.status = status;
    facts_.reason = reason;
    leaf_facts_ = {};
    std::string{}.swap(leaf_);
}

void NpmTlsCertificateParser::Begin(uint32_t body_length) {
    assert(!facts_.message_bytes);
    facts_.message_bytes = body_length;
    facts_.status = Status::kIncomplete;
    if (body_length > config_.max_certificate_message_bytes)
        Fail(Status::kLimitExceeded, "message_limit");
    else if (body_length < 6)
        Fail(Status::kMalformed, "invalid_list");
}

Error NpmTlsCertificateParser::Append(std::string_view bytes) {
    try {
        while (!bytes.empty() && facts_.status == Status::kIncomplete) {
            if (item_remaining_) {
                const size_t take = std::min<size_t>(item_remaining_, bytes.size());
                if (count_ == 1) leaf_.append(bytes.data(), take);
                bytes.remove_prefix(take);
                item_remaining_ -= take;
                list_remaining_ -= take;
                if (!item_remaining_ && count_ == 1) {
                    bool valid = false;
                    const auto error = ParseLeaf(leaf_, config_, &leaf_facts_, &valid);
                    std::string{}.swap(leaf_);
                    if (error != Error::kNone) return error;
                    if (!valid) Fail(Status::kMalformed, "invalid_leaf");
                }
                continue;
            }
            if (list_length_seen_) {
                if (list_remaining_ == 0) {
                    Fail(Status::kMalformed, "invalid_list");
                    break;
                }
                --list_remaining_;
            }
            length_value_ = (length_value_ << 8) | static_cast<uint8_t>(bytes.front());
            ++length_bytes_;
            bytes.remove_prefix(1);
            if (length_bytes_ != 3) continue;
            const uint32_t length = length_value_;
            length_bytes_ = 0;
            length_value_ = 0;
            if (!list_length_seen_) {
                list_length_seen_ = true;
                list_remaining_ = length;
                if (length != *facts_.message_bytes - 3 || length == 0) Fail(Status::kMalformed, "invalid_list");
            } else {
                ++count_;
                if (count_ == 1) facts_.leaf_der_bytes = length;
                if (length == 0 || length > list_remaining_)
                    Fail(Status::kMalformed, "invalid_list");
                else if (count_ > config_.max_certificate_count)
                    Fail(Status::kLimitExceeded, "count_limit");
                else if (count_ == 1 && length > config_.max_leaf_certificate_bytes)
                    Fail(Status::kLimitExceeded, "leaf_limit");
                else {
                    item_remaining_ = length;
                    if (count_ == 1) leaf_.reserve(length);
                }
            }
        }
        return Error::kNone;
    } catch (const std::bad_alloc&) {
        return Error::kAllocationFailed;
    }
}

Error NpmTlsCertificateParser::Finish(std::optional<int64_t> complete_at_ns) {
    if (facts_.status != Status::kIncomplete) return Error::kNone;
    if (!list_length_seen_ || list_remaining_ != 0 || item_remaining_ || length_bytes_ || count_ == 0) {
        Fail(Status::kMalformed, "invalid_list");
        return Error::kNone;
    }
    const auto length = facts_.message_bytes;
    const auto leaf_length = facts_.leaf_der_bytes;
    facts_ = std::move(leaf_facts_);
    facts_.message_bytes = length;
    facts_.leaf_der_bytes = leaf_length;
    facts_.status = Status::kComplete;
    facts_.count = count_;
    facts_.complete_at_ns = complete_at_ns;
    return Error::kNone;
}
}  // namespace flowsql::npm
