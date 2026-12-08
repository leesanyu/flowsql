// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "npm_tls_hello.h"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <charconv>
#include <memory>
#include <new>
#include <utility>

namespace flowsql::npm {
namespace {

constexpr size_t kMaxSniBytes = 255;
constexpr size_t kMaxAlpnJsonBytes = 512;
constexpr std::array<uint8_t, 32> kHelloRetryRequestRandom = {
    0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
    0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c};

class Reader {
 public:
    explicit Reader(std::string_view bytes) : bytes_(bytes) {}
    bool Take(size_t count, std::string_view* value) {
        if (count > bytes_.size()) return false;
        *value = bytes_.substr(0, count);
        bytes_.remove_prefix(count);
        return true;
    }
    bool U8(uint8_t* value) {
        std::string_view bytes;
        if (!Take(1, &bytes)) return false;
        *value = static_cast<uint8_t>(bytes[0]);
        return true;
    }
    bool U16(uint16_t* value) {
        std::string_view bytes;
        if (!Take(2, &bytes)) return false;
        *value = (static_cast<uint8_t>(bytes[0]) << 8) | static_cast<uint8_t>(bytes[1]);
        return true;
    }
    bool Empty() const { return bytes_.empty(); }
    size_t Remaining() const { return bytes_.size(); }

 private:
    std::string_view bytes_;
};

struct FingerprintViews {
    std::string_view ciphers;
    std::string_view extensions;
    std::string_view groups;
    std::string_view formats;
};

bool Grease(uint16_t value) { return (value & 0x0f0f) == 0x0a0a && (value >> 8) == (value & 0xff); }

class FingerprintWriter {
 public:
    explicit FingerprintWriter(const NpmTlsConfig& config)
        : config_(config), context_(EVP_MD_CTX_new(), EVP_MD_CTX_free) {}
    bool Start() { return context_ && EVP_DigestInit_ex(context_.get(), EVP_md5(), nullptr) == 1; }
    bool Flush() {
        const bool ok = EVP_DigestUpdate(context_.get(), buffer_.data(), used_) == 1;
        used_ = 0;
        return ok;
    }
    bool Write(std::string_view bytes) {
        length_ += static_cast<uint32_t>(bytes.size());
        if (config_.save_fingerprint_text && !too_long_) {
            if (length_ > config_.max_fingerprint_text_bytes) {
                std::string{}.swap(text_);
                too_long_ = true;
            } else
                text_.append(bytes);
        }
        while (!bytes.empty()) {
            const size_t take = std::min(bytes.size(), buffer_.size() - used_);
            std::copy_n(bytes.data(), take, buffer_.data() + used_);
            used_ += take;
            bytes.remove_prefix(take);
            if (used_ == buffer_.size() && !Flush()) return false;
        }
        return true;
    }
    bool Number(uint16_t value) {
        char number[5];
        const auto end = std::to_chars(number, number + sizeof(number), value).ptr;
        return Write({number, static_cast<size_t>(end - number)});
    }
    bool List(std::string_view bytes, uint8_t width) {
        bool first = true;
        for (size_t i = 0; i < bytes.size(); i += width) {
            const auto value = width == 2 ? (static_cast<uint8_t>(bytes[i]) << 8) | static_cast<uint8_t>(bytes[i + 1])
                                          : static_cast<uint8_t>(bytes[i]);
            if (width == 2 && Grease(value)) continue;
            if ((!first && !Write("-")) || !Number(value)) return false;
            first = false;
        }
        return true;
    }
    bool Finish(NpmTlsFingerprint* output) {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int size = 0;
        if (!Flush() || EVP_DigestFinal_ex(context_.get(), digest, &size) != 1 || size != 16) return false;
        constexpr char hex[] = "0123456789abcdef";
        std::string encoded(32, '0');
        for (unsigned i = 0; i < size; ++i) {
            encoded[2 * i] = hex[digest[i] >> 4];
            encoded[2 * i + 1] = hex[digest[i] & 15];
        }
        output->status = NpmTlsMetadataStatus::kComplete;
        output->digest = std::move(encoded);
        output->text_length = length_;
        output->text_status = !config_.save_fingerprint_text ? NpmTlsMetadataStatus::kNotSaved
                              : too_long_                    ? NpmTlsMetadataStatus::kTooLong
                                                             : NpmTlsMetadataStatus::kComplete;
        if (config_.save_fingerprint_text && !too_long_) output->text = std::move(text_);
        return true;
    }

 private:
    const NpmTlsConfig& config_;
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_;
    std::array<char, 1024> buffer_{};
    size_t used_ = 0;
    uint32_t length_ = 0;
    bool too_long_ = false;
    std::string text_;
};

bool Fingerprint(bool server, const FingerprintViews& views, const NpmTlsConfig& config, NpmTlsHelloFacts* facts) {
    auto& result = facts->fingerprint;
    result.text_status =
        config.save_fingerprint_text ? NpmTlsMetadataStatus::kUnavailable : NpmTlsMetadataStatus::kNotSaved;
    if (!config.fingerprints) {
        result.status = NpmTlsMetadataStatus::kDisabled;
        return true;
    }
    if (facts->hello_retry_request) return true;
    FingerprintWriter writer(config);
    if (!writer.Start() || !writer.Number(facts->legacy_version) || !writer.Write(",")) return false;
    if (server) {
        if (!writer.Number(*facts->cipher_suite)) return false;
    } else if (!writer.List(views.ciphers, 2))
        return false;
    if (!writer.Write(",")) return false;
    Reader extensions(views.extensions);
    bool first = true;
    while (!extensions.Empty()) {
        uint16_t type = 0, length = 0;
        std::string_view value;
        extensions.U16(&type);
        extensions.U16(&length);
        extensions.Take(length, &value);
        if (Grease(type)) continue;
        if ((!first && !writer.Write("-")) || !writer.Number(type)) return false;
        first = false;
    }
    if (!server &&
        (!writer.Write(",") || !writer.List(views.groups, 2) || !writer.Write(",") || !writer.List(views.formats, 1)))
        return false;
    return writer.Finish(&result);
}

bool ValidSni(std::string_view name) {
    if (name.empty() || name.size() > kMaxSniBytes || name.front() == '.' || name.back() == '.') return false;
    size_t label_length = 0;
    char previous = 0;
    for (unsigned char byte : name) {
        if (byte == '.') {
            if (label_length == 0 || label_length > 63 || previous == '-') return false;
            label_length = 0;
        } else {
            const bool alnum =
                (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9');
            if (!alnum && byte != '-') return false;
            if (label_length == 0 && byte == '-') return false;
            ++label_length;
        }
        previous = static_cast<char>(byte);
    }
    return label_length > 0 && label_length <= 63 && previous != '-';
}

NpmTlsHelloError ParseSni(std::string_view bytes, NpmTlsHelloFacts* facts) {
    Reader reader(bytes);
    uint16_t length = 0;
    if (!reader.U16(&length) || length != reader.Remaining() || length == 0) return NpmTlsHelloError::kMalformed;
    uint8_t type = 0;
    uint16_t name_length = 0;
    std::string_view name;
    if (!reader.U8(&type) || type != 0 || !reader.U16(&name_length) || !reader.Take(name_length, &name) ||
        !reader.Empty()) {
        return NpmTlsHelloError::kMalformed;
    }
    if (name_length > kMaxSniBytes) return NpmTlsHelloError::kLimit;
    if (!ValidSni(name)) return NpmTlsHelloError::kMalformed;
    facts->sni = std::string(name);
    return NpmTlsHelloError::kNone;
}

NpmTlsHelloError ParseAlpn(std::string_view bytes, bool server, NpmTlsHelloFacts* facts) {
    Reader reader(bytes);
    uint16_t length = 0;
    if (!reader.U16(&length) || length != reader.Remaining() || length == 0) return NpmTlsHelloError::kMalformed;
    while (!reader.Empty()) {
        uint8_t protocol_length = 0;
        std::string_view protocol;
        if (!reader.U8(&protocol_length) || protocol_length == 0 || !reader.Take(protocol_length, &protocol)) {
            return NpmTlsHelloError::kMalformed;
        }
        if (server) {
            if (facts->selected_alpn) return NpmTlsHelloError::kMalformed;
            facts->selected_alpn = std::string(protocol);
        } else {
            if (std::find(facts->offered_alpn.begin(), facts->offered_alpn.end(), protocol) !=
                facts->offered_alpn.end()) {
                return NpmTlsHelloError::kMalformed;
            }
            facts->offered_alpn.emplace_back(protocol);
        }
    }
    std::string encoded;
    const auto error =
        EncodeNpmTlsAlpnJson(server ? std::vector<std::string>{*facts->selected_alpn} : facts->offered_alpn, &encoded);
    return error;
}

NpmTlsHelloError ParseVersions(std::string_view bytes, bool server, NpmTlsHelloFacts* facts) {
    Reader reader(bytes);
    if (server) {
        uint16_t version = 0;
        if (!reader.U16(&version) || !reader.Empty()) return NpmTlsHelloError::kMalformed;
        facts->selected_version = version;
    } else {
        uint8_t length = 0;
        if (!reader.U8(&length) || length != reader.Remaining() || length == 0 || (length & 1) != 0) {
            return NpmTlsHelloError::kMalformed;
        }
        while (!reader.Empty()) {
            uint16_t version = 0;
            if (!reader.U16(&version)) return NpmTlsHelloError::kMalformed;
            facts->offered_versions.push_back(version);
        }
    }
    return NpmTlsHelloError::kNone;
}

NpmTlsHelloError ParseExtensions(Reader* hello, bool server, FingerprintViews* views, NpmTlsHelloFacts* facts) {
    if (hello->Empty()) return NpmTlsHelloError::kNone;
    uint16_t length = 0;
    std::string_view bytes;
    if (!hello->U16(&length) || length != hello->Remaining() || !hello->Take(length, &bytes)) {
        return NpmTlsHelloError::kMalformed;
    }
    views->extensions = bytes;
    Reader extensions(bytes);
    std::bitset<65536> seen;
    bool seen_sni = false;
    bool seen_alpn = false;
    bool seen_versions = false;
    while (!extensions.Empty()) {
        uint16_t type = 0;
        uint16_t extension_length = 0;
        std::string_view value;
        if (!extensions.U16(&type) || !extensions.U16(&extension_length) ||
            !extensions.Take(extension_length, &value)) {
            return NpmTlsHelloError::kMalformed;
        }
        if (seen.test(type)) return NpmTlsHelloError::kMalformed;
        seen.set(type);
        NpmTlsHelloError error = NpmTlsHelloError::kNone;
        if (type == 0) {
            if (seen_sni) return NpmTlsHelloError::kMalformed;
            seen_sni = true;
            if (server)
                error = value.empty() ? NpmTlsHelloError::kNone : NpmTlsHelloError::kMalformed;
            else
                error = ParseSni(value, facts);
        } else if (type == 16) {
            if (seen_alpn) return NpmTlsHelloError::kMalformed;
            seen_alpn = true;
            error = ParseAlpn(value, server, facts);
        } else if (type == 43) {
            if (seen_versions) return NpmTlsHelloError::kMalformed;
            seen_versions = true;
            error = ParseVersions(value, server, facts);
        } else if (type == 10 && !server) {
            Reader list(value);
            uint16_t size = 0;
            if (!list.U16(&size) || size == 0 || (size & 1) || size != list.Remaining() ||
                !list.Take(size, &views->groups))
                return NpmTlsHelloError::kMalformed;
        } else if (type == 11) {
            Reader list(value);
            uint8_t size = 0;
            std::string_view formats;
            if (!list.U8(&size) || size == 0 || size != list.Remaining() || !list.Take(size, &formats))
                return NpmTlsHelloError::kMalformed;
            if (!server) views->formats = formats;
        } else if (type == 20 && server) {
            if (value.size() != 1) return NpmTlsHelloError::kMalformed;
            facts->server_certificate_type = static_cast<uint8_t>(value[0]);
        }
        if (error != NpmTlsHelloError::kNone) return error;
    }
    return NpmTlsHelloError::kNone;
}

NpmTlsHelloError ParseClient(std::string_view body, FingerprintViews* views, NpmTlsHelloFacts* facts) {
    Reader reader(body);
    std::string_view random;
    uint8_t session_length = 0;
    std::string_view ignored;
    uint16_t cipher_length = 0;
    uint8_t compression_length = 0;
    if (!reader.U16(&facts->legacy_version) || !reader.Take(32, &random) || !reader.U8(&session_length) ||
        session_length > 32 || !reader.Take(session_length, &ignored) || !reader.U16(&cipher_length) ||
        cipher_length < 2 || (cipher_length & 1) != 0 || !reader.Take(cipher_length, &views->ciphers) ||
        !reader.U8(&compression_length) || compression_length == 0 || !reader.Take(compression_length, &ignored)) {
        return NpmTlsHelloError::kMalformed;
    }
    if (ignored.find('\0') == std::string_view::npos) return NpmTlsHelloError::kMalformed;
    return ParseExtensions(&reader, false, views, facts);
}

NpmTlsHelloError ParseServer(std::string_view body, FingerprintViews* views, NpmTlsHelloFacts* facts) {
    Reader reader(body);
    std::string_view random;
    uint8_t session_length = 0;
    std::string_view ignored;
    uint16_t cipher = 0;
    uint8_t compression = 0;
    if (!reader.U16(&facts->legacy_version) || !reader.Take(32, &random) || !reader.U8(&session_length) ||
        session_length > 32 || !reader.Take(session_length, &ignored) || !reader.U16(&cipher) ||
        !reader.U8(&compression) || compression != 0) {
        return NpmTlsHelloError::kMalformed;
    }
    facts->cipher_suite = cipher;
    facts->hello_retry_request =
        std::equal(random.begin(), random.end(), kHelloRetryRequestRandom.begin(),
                   [](char byte, uint8_t expected) { return static_cast<uint8_t>(byte) == expected; });
    return ParseExtensions(&reader, true, views, facts);
}

}  // namespace

NpmTlsHelloError EncodeNpmTlsAlpnJson(const std::vector<std::string>& protocols, std::string* output) {
    if (output == nullptr) return NpmTlsHelloError::kInvalidOutput;
    try {
        std::string next = "[";
        constexpr char kHex[] = "0123456789abcdef";
        for (const auto& protocol : protocols) {
            if (protocol.empty() || protocol.size() > 255) return NpmTlsHelloError::kMalformed;
            if (next.size() > 1) next += ',';
            next += '"';
            for (unsigned char byte : protocol) {
                if (byte == '"' || byte == '\\') {
                    next += '\\';
                    next += static_cast<char>(byte);
                } else if (byte < 0x20 || byte > 0x7e) {
                    next += "\\u00";
                    next += kHex[byte >> 4];
                    next += kHex[byte & 0x0f];
                } else {
                    next += static_cast<char>(byte);
                }
                if (next.size() + 2 > kMaxAlpnJsonBytes) return NpmTlsHelloError::kLimit;
            }
            next += '"';
        }
        next += ']';
        if (next.size() > kMaxAlpnJsonBytes) return NpmTlsHelloError::kLimit;
        *output = std::move(next);
        return NpmTlsHelloError::kNone;
    } catch (const std::bad_alloc&) {
        return NpmTlsHelloError::kAllocationFailed;
    }
}

bool NpmTlsCryptoAvailable(const NpmTlsConfig& config) {
    for (const auto& item :
         {std::pair{config.fingerprints, "MD5"}, std::pair{config.extract_server_certificate, "SHA256"}}) {
        if (!item.first) continue;
        std::unique_ptr<EVP_MD, decltype(&EVP_MD_free)> digest(EVP_MD_fetch(nullptr, item.second, nullptr),
                                                               EVP_MD_free);
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        if (!digest || !context || EVP_DigestInit_ex(context.get(), digest.get(), nullptr) != 1) return false;
    }
    return true;
}

NpmTlsHelloError ParseNpmTlsHello(uint8_t message_type, std::string_view body, std::optional<int64_t> complete_at_ns,
                                  const NpmTlsConfig& config, NpmTlsHelloFacts* output) {
    if (output == nullptr) return NpmTlsHelloError::kInvalidOutput;
    if (message_type != 1 && message_type != 2) return NpmTlsHelloError::kMalformed;
    try {
        NpmTlsHelloFacts next;
        next.complete_at_ns = complete_at_ns;
        FingerprintViews views;
        const auto error = message_type == 1 ? ParseClient(body, &views, &next) : ParseServer(body, &views, &next);
        if (error == NpmTlsHelloError::kNone && !Fingerprint(message_type == 2, views, config, &next))
            return NpmTlsHelloError::kCryptoUnavailable;
        if (error == NpmTlsHelloError::kNone) *output = std::move(next);
        return error;
    } catch (const std::bad_alloc&) {
        return NpmTlsHelloError::kAllocationFailed;
    }
}

}  // namespace flowsql::npm
