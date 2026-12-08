// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <operators/npm_basic/modules/tls/npm_tls_result_encoder.h>

#include <arrow/api.h>

#include <cassert>
#include <cerrno>
#include <cstring>
#include <memory>
#include <type_traits>

namespace npm = flowsql::npm;

namespace {

class Budget final : public npm::INpmTaskBudget {
 public:
    npm::NpmBudgetError Reserve(npm::NpmBudgetCategory category, uint64_t bytes) override {
        assert(category == npm::NpmBudgetCategory::kModuleState);
        if (bytes > limit - used) return npm::NpmBudgetError::kTrackedLimitExceeded;
        used += bytes;
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetError Release(npm::NpmBudgetCategory category, uint64_t bytes) override {
        assert(category == npm::NpmBudgetCategory::kModuleState && bytes <= used);
        used -= bytes;
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetUsage Usage() const override { return {0, used, 0, 0}; }
    uint64_t used = 0;
    uint64_t limit = 1024 * 1024;
};

class FailingPool final : public arrow::MemoryPool {
 public:
    arrow::Status Allocate(int64_t, int64_t, uint8_t**) override { return arrow::Status::OutOfMemory("tls test"); }
    arrow::Status Reallocate(int64_t, int64_t, int64_t, uint8_t**) override {
        return arrow::Status::OutOfMemory("tls test");
    }
    void Free(uint8_t*, int64_t, int64_t) override {}
    int64_t bytes_allocated() const override { return 0; }
    int64_t max_memory() const override { return 0; }
    int64_t total_bytes_allocated() const override { return 0; }
    int64_t num_allocations() const override { return 0; }
    std::string backend_name() const override { return "tls_test_failure"; }
};

template <typename Address>
class Emitter final : public npm::INpmResultEmitter {
 public:
    explicit Emitter(std::shared_ptr<Budget> budget) : budget_(std::move(budget)) {}
    int Emit(std::string_view entity, const arrow::RecordBatch& rows) override {
        ++calls;
        assert(entity == (sizeof(Address) == 4 ? "tls_handshake_ipv4" : "tls_handshake_ipv6") && budget_->used > 0);
        const auto descriptor = npm::NpmTlsHandshakeEntityDescriptor(
            sizeof(Address) == 4 ? flowsql::packet::AddressFamily::kIPv4 : flowsql::packet::AddressFamily::kIPv6);
        assert(npm::ValidateNpmEntityRows("tls", descriptor, rows).error == npm::NpmProtocolContractError::kNone);
        assert(rows.schema()->Equals(*descriptor.schema, true) && rows.num_rows() == 1);
        auto domain = std::static_pointer_cast<arrow::UInt64Array>(rows.GetColumnByName("observation_domain_id"));
        auto outcome = std::static_pointer_cast<arrow::StringArray>(rows.GetColumnByName("outcome"));
        auto reason = std::static_pointer_cast<arrow::StringArray>(rows.GetColumnByName("incomplete_reason"));
        auto alpn = std::static_pointer_cast<arrow::StringArray>(rows.GetColumnByName("client_alpn_protocols"));
        auto version = std::static_pointer_cast<arrow::UInt16Array>(rows.GetColumnByName("selected_version"));
        auto selected_alpn = std::static_pointer_cast<arrow::StringArray>(rows.GetColumnByName("selected_alpn"));
        assert(domain->Value(0) == 44 && outcome->GetString(0) == "server_hello_observed");
        assert(reason->GetString(0) == expected_reason);
        assert(alpn->GetString(0) == "[\"h2\",\"http/1.1\"]");
        assert(version->Value(0) == expected_version);
        if (expected_selected_alpn) {
            assert(selected_alpn->GetString(0) == *expected_selected_alpn);
        } else {
            assert(selected_alpn->IsNull(0));
        }
        const auto a_ip = rows.GetColumnByName("a_ip");
        if constexpr (sizeof(Address) == 4) {
            assert(std::static_pointer_cast<arrow::UInt32Array>(a_ip)->Value(0) == 0xc0000201U);
        } else {
            const uint8_t bytes[16] = {0x20, 1, 0x0d, 0xb8, 0, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
            assert(std::memcmp(std::static_pointer_cast<arrow::FixedSizeBinaryArray>(a_ip)->GetValue(0), bytes, 16) ==
                   0);
        }
        assert(!rows.GetColumnByName("ip_family"));
        assert(rows.num_columns() == 52);
        assert(std::static_pointer_cast<arrow::UInt32Array>(rows.GetColumnByName("primary_label_id"))->Value(0) ==
               1001);
        assert(std::static_pointer_cast<arrow::StringArray>(rows.GetColumnByName("ja3"))->GetString(0) ==
               std::string(32, 'a'));
        assert(std::static_pointer_cast<arrow::StringArray>(rows.GetColumnByName("ja3_text_status"))->GetString(0) ==
               "too_long");
        assert(rows.GetColumnByName("ja3_text")->IsNull(0));
        assert(std::static_pointer_cast<arrow::StringArray>(rows.GetColumnByName("server_certificate_status"))
                   ->GetString(0) == "complete");
        assert(std::static_pointer_cast<arrow::Int64Array>(rows.GetColumnByName("server_leaf_not_after_unix_s"))
                   ->Value(0) == 253402214400LL);
        owned = rows.Slice(0);

        return error;
    }
    std::shared_ptr<arrow::RecordBatch> owned;
    int calls = 0;
    int error = 0;
    uint16_t expected_version = 0x0304;
    std::string expected_reason = "encrypted_after_server_hello";
    std::optional<std::string> expected_selected_alpn;

 private:
    std::shared_ptr<Budget> budget_;
};

template <typename Address>
void TestEncoder() {
    auto budget = std::make_shared<Budget>();
    Emitter<Address> emitter(budget);
    npm::NpmTlsFamilyResult<Address> session;
    session.observation_domain_id = 44;
    if constexpr (sizeof(Address) == 4) {
        session.a_ip = Address{{192, 0, 2, 1}};
        session.b_ip = Address{{198, 51, 100, 2}};
    } else {
        session.a_ip = Address{{0x20, 1, 0x0d, 0xb8, 0, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}};
        session.b_ip = Address{{0x20, 1, 0x0d, 0xb8, 0, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2}};
    }
    session.a_port = 53000;
    session.b_port = 443;
    auto& row = session.transaction;
    row.handshake.entity_instance_id = 9;
    row.handshake.session_id = 7;
    row.handshake.phase = npm::NpmTlsHandshakePhase::kClosed;
    row.handshake.first_client_hello.emplace();
    row.handshake.first_client_hello->offered_versions = {0x0304};
    row.handshake.first_client_hello->offered_alpn = {"h2", "http/1.1"};
    row.handshake.first_client_hello->sni = "example.com";
    row.handshake.first_client_hello->complete_at_ns = 10;
    row.handshake.final_server_hello.emplace();
    row.handshake.final_server_hello->selected_version = 0x0304;
    row.handshake.final_server_hello->cipher_suite = 0x1301;
    row.handshake.final_server_hello->complete_at_ns = 20;
    row.outcome = npm::NpmTlsOutcome::kServerHelloObserved;
    row.incomplete_reason = npm::NpmTlsIncompleteReason::kEncryptedAfterServerHello;
    row.observed_at_ns = 20;
    row.server_hello_latency_ns = 10;
    row.primary_label_id = 1001;
    row.ja3.digest = std::string(32, 'a');
    row.ja3.status = npm::NpmTlsMetadataStatus::kComplete;
    row.ja3.text_status = npm::NpmTlsMetadataStatus::kTooLong;
    row.ja3.text_length = 5000;
    row.server_certificate.status = npm::NpmTlsMetadataStatus::kComplete;
    row.server_certificate.subject = "CN=example.com";
    row.server_certificate.not_after_unix_s = 253402214400LL;
    assert(npm::EmitNpmTlsHandshake(session, budget, emitter) == 0);
    assert(budget->used == 0 && emitter.calls == 1);
    emitter.error = EIO;
    assert(npm::EmitNpmTlsHandshake(session, budget, emitter) == EIO);
    assert(budget->used == 0 && emitter.calls == 2);
    budget->limit = 1;
    assert(npm::EmitNpmTlsHandshake(session, budget, emitter) == ENOSPC);
    assert(budget->used == 0 && emitter.calls == 2);
    budget->limit = 1024 * 1024;
    FailingPool pool;
    assert(npm::EmitNpmTlsHandshake(session, budget, emitter, &pool) == ENOMEM);
    assert(budget->used == 0 && emitter.calls == 2);
    row.handshake.final_server_hello->selected_version = 0x0303;
    row.handshake.final_server_hello->selected_alpn = std::string("h\0\xff\"", 4);
    row.incomplete_reason = npm::NpmTlsIncompleteReason::kSessionEndAfterServerHello;
    emitter.error = 0;
    emitter.expected_version = 0x0303;
    emitter.expected_reason = "session_end_after_server_hello";
    emitter.expected_selected_alpn = "\"h\\u0000\\u00ff\\\"\"";
    assert(npm::EmitNpmTlsHandshake(session, budget, emitter) == 0);
    assert(budget->used == 0 && emitter.calls == 3);
    row.server_certificate.subject = "overwritten";
    assert(std::static_pointer_cast<arrow::StringArray>(emitter.owned->GetColumnByName("server_leaf_subject"))
               ->GetString(0) == "CN=example.com");
    row.handshake.entity_instance_id = 0;
    assert(npm::EmitNpmTlsHandshake(session, budget, emitter) == EINVAL);
}

}  // namespace

int main() {
    TestEncoder<flowsql::network::IPv4Address>();
    TestEncoder<flowsql::network::IPv6Address>();
}
