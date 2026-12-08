// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef FLOWSQL_NPM_TLS_TEST_FIXTURE_H_
#define FLOWSQL_NPM_TLS_TEST_FIXTURE_H_
#include <openssl/evp.h>
#include <cassert>
#include <string>
#include <string_view>
namespace flowsql::npm::test {
inline std::string Leaf() {
    const std::string base64 =
        "MIIBSDCB8KADAgECAgIwOTAKBggqhkjOPQQDAjAtMRUwEwYDVQQKDAxGbG93U1FMIFRlc3QxFDASBgNVBAMMC2V4YW1wbGUuY29tMCAXDTQ5MT"
        "IzMTAwMDAwMFoYDzIwNTAwMTAyMDAwMDAwWjAtMRUwEwYDVQQKDAxGbG93U1FMIFRlc3QxFDASBgNVBAMMC2V4YW1wbGUuY29tMFkwEwYHKoZI"
        "zj0CAQYIKoZIzj0DAQcDQgAEE/ZTr24nddcYeIW4QGLgVAZX/F/9HKyKI4yM+scAsClZtza/"
        "PY0GE7XlROpvQae+Kx41gqZBlSxzWO4WFJ5NwzAKBggqhkjOPQQDAgNHADBEAiB8S7xGMQRWmuK+"
        "4sX3Rk0cY6XSUJvNLsTcvsLX0rrFPgIgDlMseVuPQEhKZ/3hlW0uFEeNIM4gF2gl3G8fDwkFVQo=";
    std::string result(base64.size(), '\0');
    const int size =
        EVP_DecodeBlock(reinterpret_cast<unsigned char*>(result.data()),
                        reinterpret_cast<const unsigned char*>(base64.data()), static_cast<int>(base64.size()));
    assert(size > 0);
    size_t padding = 0;
    for (auto i = base64.size(); i > 0 && base64[i - 1] == '='; --i) ++padding;
    result.resize(static_cast<size_t>(size) - padding);
    return result;
}
inline constexpr const char* kLeafSha256 = "69913314a93eff09a1e8068d49e5ff8375e5edfe3faa42bfe0eabbf5229c25bb";
inline constexpr int64_t kLeafBefore = 2524521600;
inline constexpr int64_t kLeafAfter = 2524694400;
inline void U16(std::string* out, uint16_t n) {
    out->push_back(static_cast<char>(n >> 8));
    out->push_back(static_cast<char>(n));
}
inline void U24(std::string* out, uint32_t n) {
    out->push_back(static_cast<char>(n >> 16));
    U16(out, static_cast<uint16_t>(n));
}
inline std::string Certificate(std::string leaf, unsigned count = 1) {
    std::string items;
    U24(&items, static_cast<uint32_t>(leaf.size()));
    items += leaf;
    for (unsigned i = 1; i < count; ++i) {
        U24(&items, 3);
        items += "abc";
    }
    std::string body;
    U24(&body, static_cast<uint32_t>(items.size()));
    return body + items;
}
inline std::string Message(uint8_t type, std::string body) {
    std::string out(1, static_cast<char>(type));
    U24(&out, static_cast<uint32_t>(body.size()));
    return out + body;
}
inline std::string Record(uint8_t type, std::string body) {
    std::string out(1, static_cast<char>(type));
    out += std::string("\x03\x03", 2);
    U16(&out, static_cast<uint16_t>(body.size()));
    return out + body;
}
inline std::string Extension(uint16_t type, std::string value) {
    std::string out;
    U16(&out, type);
    U16(&out, static_cast<uint16_t>(value.size()));
    return out + value;
}
inline std::string Client(bool tls13 = false) {
    std::string out("\x03\x03", 2);
    out += std::string(32, 'c');
    out += std::string("\x00\x00\x02\x13\x01\x01\x00", 7);
    if (tls13) {
        auto ext = Extension(43, std::string("\x02\x03\x04", 3));
        U16(&out, static_cast<uint16_t>(ext.size()));
        out += ext;
    }
    return Message(1, out);
}
inline std::string Server(bool tls13 = false, uint8_t certificate_type = 0) {
    std::string out("\x03\x03", 2);
    out += std::string(32, 's');
    out += std::string("\x00\x13\x01\x00", 4);
    auto ext = tls13 ? Extension(43, std::string("\x03\x04", 2)) : std::string{};
    if (certificate_type) ext += Extension(20, std::string(1, static_cast<char>(certificate_type)));
    if (!ext.empty()) {
        U16(&out, static_cast<uint16_t>(ext.size()));
        out += ext;
    }
    return Message(2, out);
}
}  // namespace flowsql::npm::test
#endif
