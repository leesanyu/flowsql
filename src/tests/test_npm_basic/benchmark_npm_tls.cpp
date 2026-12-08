// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <arrow/api.h>
#include <malloc.h>
#include <openssl/crypto.h>
#include <openssl/x509.h>
#include <operators/npm_basic/modules/tls/npm_tls_module.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include "npm_tls_test_fixture.h"

// Single-threaded instrumentation. C++ ordinary new and OpenSSL native allocations are counted separately;
// Arrow reports its own allocator. Peaks are live malloc usable bytes, not RSS or allocator arena sizes.
namespace allocations {
struct Stats {
    bool enabled = false;
    uint64_t calls = 0, bytes = 0, live = 0, peak = 0, start = 0;
    void Add(void* p, size_t n) {
        if (!p) return;
        live += malloc_usable_size(p);
        if (enabled) {
            ++calls;
            bytes += n;
            peak = std::max(peak, live);
        }
    }
    void Drop(void* p) {
        if (p) live -= malloc_usable_size(p);
    }
    void Begin() {
        calls = bytes = 0;
        peak = start = live;
        enabled = true;
    }
};
Stats cpp, crypto;
void* CryptoMalloc(size_t n, const char*, int) {
    auto* p = std::malloc(n);
    crypto.Add(p, n);
    return p;
}
void CryptoFree(void* p, const char*, int) {
    crypto.Drop(p);
    std::free(p);
}
void* CryptoRealloc(void* p, size_t n, const char*, int) {
    if (!n) {
        CryptoFree(p, nullptr, 0);
        return nullptr;
    }
    const size_t old = p ? malloc_usable_size(p) : 0;
    auto* next = std::realloc(p, n);
    if (next) {
        crypto.live -= old;
        crypto.Add(next, n);
    }
    return next;
}
}  // namespace allocations
void* operator new(std::size_t n) {
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    allocations::cpp.Add(p, n);
    return p;
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept {
    allocations::cpp.Drop(p);
    std::free(p);
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }

namespace npm = flowsql::npm;
namespace f = flowsql::npm::test;
namespace {
void Require(bool value) {
    if (!value) {
        std::fputs("TLS benchmark invariant failed\n", stderr);
        std::abort();
    }
}
class Budget final : public npm::INpmTaskBudget {
 public:
    npm::NpmBudgetError Reserve(npm::NpmBudgetCategory, uint64_t bytes) override {
        used += bytes;
        peak = std::max(peak, used);
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetError Release(npm::NpmBudgetCategory, uint64_t bytes) override {
        Require(bytes <= used);
        used -= bytes;
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetUsage Usage() const override { return {0, used, 0, 0}; }
    uint64_t used = 0, peak = 0;
};
class Emitter final : public npm::INpmResultEmitter {
 public:
    int Emit(std::string_view, const arrow::RecordBatch& batch) override {
        rows += batch.num_rows();
        columns = batch.num_columns();
        arrow_live = std::max(arrow_live, arrow::default_memory_pool()->bytes_allocated());
        for (int i = 0; i < batch.num_columns(); ++i)
            if (batch.column(i)->type_id() == arrow::Type::STRING) {
                const auto& values = static_cast<const arrow::StringArray&>(*batch.column(i));
                if (!values.IsNull(0)) output_text += values.value_length(0);
            }
        return 0;
    }
    uint64_t rows = 0, output_text = 0;
    int columns = 0;
    int64_t arrow_live = 0;
};
class Cursor final : public npm::INpmTcpStreamCursor {
 public:
    Cursor(std::string_view data, size_t fragment) : data_(data), fragment_(fragment) {}
    bool Peek(npm::NpmTcpStreamEvent* e) const override {
        if (offset_ == data_.size()) return false;
        const size_t take = std::min(fragment_, data_.size() - offset_);
        e->kind = npm::NpmTcpStreamEventKind::kData;
        e->begin = offset_;
        e->end = offset_ + take;
        e->bytes = {reinterpret_cast<const uint8_t*>(data_.data() + offset_), take};
        e->captured_at_ns = 200;
        return true;
    }
    int Consume(uint64_t n) override {
        offset_ += n;
        return 0;
    }

 private:
    std::string_view data_;
    size_t fragment_, offset_ = 0;
};
std::string Records(std::string_view message) {
    std::string result;
    for (size_t i = 0; i < message.size(); i += 16384) result += f::Record(22, std::string(message.substr(i, 16384)));
    return result;
}
std::string Leaf(size_t padding) {
    auto leaf = f::Leaf();
    if (!padding) return leaf;
    const auto* p = reinterpret_cast<const unsigned char*>(leaf.data());
    std::unique_ptr<X509, decltype(&X509_free)> cert(d2i_X509(nullptr, &p, leaf.size()), X509_free);
    Require(bool(cert));
    std::unique_ptr<ASN1_OCTET_STRING, decltype(&ASN1_OCTET_STRING_free)> value(ASN1_OCTET_STRING_new(),
                                                                                ASN1_OCTET_STRING_free);
    const std::string text(padding, 'x');
    Require(ASN1_OCTET_STRING_set(value.get(), reinterpret_cast<const unsigned char*>(text.data()), text.size()) == 1);
    std::unique_ptr<ASN1_OBJECT, decltype(&ASN1_OBJECT_free)> oid(OBJ_txt2obj("1.3.6.1.4.1.55555.1", 1),
                                                                  ASN1_OBJECT_free);
    std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> ext(
        X509_EXTENSION_create_by_OBJ(nullptr, oid.get(), 0, value.get()), X509_EXTENSION_free);
    Require(ext && X509_add_ext(cert.get(), ext.get(), -1) == 1);
    if (padding == 150000) {
        const unsigned char name[] = "x";
        for (int i = 0; i < 4000; ++i) {
            Require(X509_NAME_add_entry_by_NID(X509_get_subject_name(cert.get()), NID_commonName, MBSTRING_ASC, name, 1,
                                               -1, 0) == 1);
            Require(X509_NAME_add_entry_by_NID(X509_get_issuer_name(cert.get()), NID_commonName, MBSTRING_ASC, name, 1,
                                               -1, 0) == 1);
        }
    }
    // Fixture DER only: metadata extraction intentionally does not verify signatures.
    Require(i2d_re_X509_tbs(cert.get(), nullptr) > 0);
    const int n = i2d_X509(cert.get(), nullptr);
    Require(n > 0);
    leaf.resize(n);
    auto* out = reinterpret_cast<unsigned char*>(leaf.data());
    Require(i2d_X509(cert.get(), &out) == n);
    return leaf;
}
struct Case {
    int extensions;
    size_t leaf_padding;
    unsigned count;
    size_t fragment;
};
void Run(Case c, int mode, bool chain, bool measured) {
    npm::NpmTlsConfig config;
    config.primary_label_ids = {1001};
    config.fingerprints = mode != 0 && mode != 2;
    config.extract_server_certificate = mode >= 2;
    config.save_fingerprint_text = mode >= 4;
    config.max_fingerprint_text_bytes = mode == 5 ? 65536 : 4096;
    if (c.leaf_padding >= 100000 || c.count == 256) {
        config.max_certificate_message_bytes = 1048576;
        config.max_leaf_certificate_bytes = 262144;
        config.max_certificate_count = 256;
        config.max_certificate_field_bytes = 65536;
    }
    auto client = f::Client();
    if (c.extensions) {
        std::string ext;
        for (int i = 0; i < c.extensions; ++i) ext += f::Extension(static_cast<uint16_t>(1000 + i), "");
        auto body = client.substr(4);
        f::U16(&body, ext.size());
        body += ext;
        client = f::Message(1, body);
    }
    const auto leaf = Leaf(c.leaf_padding);
    Require(leaf.size() <= config.max_leaf_certificate_bytes);
    std::string items;
    for (unsigned i = 0; i < c.count; ++i) {
        f::U24(&items, leaf.size());
        items += leaf;
    }
    std::string certificate;
    f::U24(&certificate, items.size());
    certificate += items;
    const auto request = Records(client);
    const auto response = Records(f::Server() + f::Message(11, certificate)) + f::Record(20, std::string(1, 1));
    // Validate the exact generated fixtures outside the timing/allocation interval.
    if (config.extract_server_certificate) {
        npm::NpmTlsCertificateParser check(config);
        check.Begin(certificate.size());
        Require(check.Append(certificate) == npm::NpmTlsCertificateError::kNone);
        Require(check.Finish(200) == npm::NpmTlsCertificateError::kNone);
        Require(check.Facts().status == npm::NpmTlsMetadataStatus::kComplete);
    }
    if (config.fingerprints) {
        npm::NpmTlsHelloFacts check;
        Require(npm::ParseNpmTlsHello(1, std::string_view(client).substr(4), 200, config, &check) ==
                npm::NpmTlsHelloError::kNone);
        Require(check.fingerprint.status == npm::NpmTlsMetadataStatus::kComplete);
    }
    auto budget = std::make_shared<Budget>();
    Emitter emitter;
    npm::NpmSessionKey4 key;
    key.transport_protocol = 6;
    key.a_port = 45000;
    key.b_port = 443;
    key.a_ip = {{192, 0, 2, 1}};
    key.b_ip = {{198, 51, 100, 2}};
    key.observation_domain_id = 77;
    npm::NpmSessionView session;
    session.session_id = 1;
    session.primary_label_id = 1001;
    session.key = npm::NpmSessionKeyView(key);
    const size_t iterations =
        measured ? (c.leaf_padding >= 100000 ? 10 : (c.extensions || c.leaf_padding ? 100 : 500)) : 2;
    auto* pool = arrow::default_memory_pool();
    const auto arrow_calls = pool->num_allocations(), arrow_bytes = pool->total_bytes_allocated();
    uint64_t retained = 0;
    allocations::cpp.Begin();
    allocations::crypto.Begin();
    const auto begin = std::chrono::steady_clock::now();
    for (size_t i = 0; i < iterations; ++i) {
        npm::NpmTcpStreamContext context;
        context.session = &session;
        context.origin = npm::NpmTcpStreamOrigin::kSyn;
        context.observed_at_ns = 200;
        if (chain) {
            npm::NpmTlsProtocolModule module(config, budget);
            context.direction = npm::NpmPacketDirection::kAToB;
            Cursor a(request, c.fragment);
            Require(module.OnTcpStreamReadable(context, a, emitter) == 0);
            context.direction = npm::NpmPacketDirection::kBToA;
            Cursor b(response, c.fragment);
            Require(module.OnTcpStreamReadable(context, b, emitter) == 0);
            module.Abort();
            Require(budget->used == 0);
        } else {
            npm::NpmTlsFramer framer(config);
            std::vector<npm::NpmTlsFramedEvent> events;
            for (bool server : {false, true}) {
                context.direction = server ? npm::NpmPacketDirection::kBToA : npm::NpmPacketDirection::kAToB;
                const auto& bytes = server ? response : request;
                for (size_t offset = 0; offset < bytes.size(); offset += c.fragment) {
                    npm::NpmTcpStreamEvent e;
                    e.kind = npm::NpmTcpStreamEventKind::kData;
                    e.begin = offset;
                    const auto view = std::string_view(bytes).substr(offset, c.fragment);
                    e.end = offset + view.size();
                    e.bytes = {reinterpret_cast<const uint8_t*>(view.data()), view.size()};
                    e.captured_at_ns = 200;
                    Require(framer.Consume(context, e, &events) == npm::NpmTlsFramerError::kNone);
                    retained = std::max<uint64_t>(retained, framer.RetainedBytes());
                }
            }
            Require(events.size() == 4);
        }
    }
    const auto ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - begin).count();
    allocations::cpp.enabled = allocations::crypto.enabled = false;
    Require(budget->used == 0 && pool->bytes_allocated() == 0);
    if (chain) Require(emitter.rows == iterations);
    if (measured) {
        const double per = double(ns) / iterations;
        const auto& cpp = allocations::cpp;
        const auto& crypto = allocations::crypto;
        std::printf(
            "{\"variant\":\"current\",\"stage\":\"%s\",\"extensions\":%d,\"leaf_bytes\":%zu,\"chain_count\":%u,"
            "\"fragment\":%zu,\"mode\":%d,\"iterations\":%zu,\"wire_bytes\":%zu,\"hello_copy_bytes\":%zu,\"leaf_copy_"
            "bytes\":%zu,\"retained_api_peak\":%llu,\"output_text_bytes\":%.2f,\"cpp_calls\":%.2f,\"cpp_bytes\":%.2f,"
            "\"cpp_peak\":%llu,\"openssl_calls\":%.2f,\"openssl_bytes\":%.2f,\"openssl_peak\":%llu,\"arrow_calls\":%."
            "2f,\"arrow_bytes\":%.2f,\"arrow_live_at_emit\":%lld,\"budget_peak\":%llu,\"budget_after_abort\":%llu,"
            "\"columns\":%d,\"ns_per_handshake\":%.2f,\"handshakes_per_second\":%.2f}\n",
            chain ? "stream_transaction_arrow" : "parse", c.extensions, leaf.size(), c.count, c.fragment, mode,
            iterations, request.size() + response.size(), client.size() - 4 + f::Server().size() - 4,
            config.extract_server_certificate ? leaf.size() : 0, static_cast<unsigned long long>(retained),
            double(emitter.output_text) / iterations, double(cpp.calls) / iterations, double(cpp.bytes) / iterations,
            static_cast<unsigned long long>(cpp.peak - cpp.start), double(crypto.calls) / iterations,
            double(crypto.bytes) / iterations, static_cast<unsigned long long>(crypto.peak - crypto.start),
            double(pool->num_allocations() - arrow_calls) / iterations,
            double(pool->total_bytes_allocated() - arrow_bytes) / iterations,
            static_cast<long long>(emitter.arrow_live), static_cast<unsigned long long>(budget->peak),
            static_cast<unsigned long long>(budget->used), emitter.columns, per, 1e9 / per);
    }
}
}  // namespace
int main() {
    Require(CRYPTO_set_mem_functions(allocations::CryptoMalloc, allocations::CryptoRealloc, allocations::CryptoFree) ==
            1);
    for (const auto c : {Case{0, 0, 1, 256}, Case{0, 0, 16, 4096}, Case{8000, 0, 16, 256}, Case{8000, 48000, 1, 4096},
                         Case{0, 261760, 1, 4096}, Case{0, 150000, 1, 256}, Case{0, 0, 256, 4096}})
        for (int mode = 0; mode < 6; ++mode)
            for (bool chain : {false, true}) {
                Run(c, mode, chain, false);
                Run(c, mode, chain, true);
            }
}
