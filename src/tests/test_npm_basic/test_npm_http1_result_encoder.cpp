// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <operators/npm_basic/modules/http1/npm_http1_result_encoder.h>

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
    npm::NpmBudgetError Reserve(npm::NpmBudgetCategory, uint64_t bytes) override {
        if (bytes > limit - used) return npm::NpmBudgetError::kTrackedLimitExceeded;
        used += bytes;
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetError Release(npm::NpmBudgetCategory, uint64_t bytes) override {
        assert(bytes <= used);
        used -= bytes;
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetUsage Usage() const override { return {0, used, 0, 0}; }
    uint64_t used = 0;
    uint64_t limit = 1024 * 1024;
};

class FailingPool final : public arrow::MemoryPool {
 public:
    arrow::Status Allocate(int64_t, int64_t, uint8_t**) override {
        return arrow::Status::OutOfMemory("injected HTTP/1 encoding failure");
    }
    arrow::Status Reallocate(int64_t, int64_t, int64_t, uint8_t**) override {
        return arrow::Status::OutOfMemory("injected HTTP/1 encoding failure");
    }
    void Free(uint8_t*, int64_t, int64_t) override {}
    int64_t bytes_allocated() const override { return 0; }
    int64_t max_memory() const override { return 0; }
    int64_t total_bytes_allocated() const override { return 0; }
    int64_t num_allocations() const override { return 0; }
    std::string backend_name() const override { return "http1_test_failure"; }
};

template <typename Address>
class Emitter final : public npm::INpmResultEmitter {
 public:
    explicit Emitter(std::shared_ptr<Budget> budget) : budget_(std::move(budget)) {}
    int Emit(std::string_view entity, const arrow::RecordBatch& rows) override {
        ++calls;
        assert(entity == (sizeof(Address) == 4 ? "http1_transaction_ipv4" : "http1_transaction_ipv6") &&
               budget_->used > 0);
        auto descriptor = npm::NpmHttp1TransactionEntityDescriptor(
            sizeof(Address) == 4 ? flowsql::packet::AddressFamily::kIPv4 : flowsql::packet::AddressFamily::kIPv6);
        assert(npm::ValidateNpmEntityRows("http1", descriptor, rows).error == npm::NpmProtocolContractError::kNone);
        assert(rows.schema()->Equals(*descriptor.schema, true) && rows.num_rows() == 1);
        auto domain = std::static_pointer_cast<arrow::UInt64Array>(rows.GetColumnByName("observation_domain_id"));
        assert(domain->Value(0) == 44 && rows.num_columns() == 86);
        assert(!rows.GetColumnByName("target"));
        batch = rows.Slice(0, 1);
        const auto a_ip = rows.GetColumnByName("a_ip");
        if constexpr (sizeof(Address) == 4) {
            assert(std::static_pointer_cast<arrow::UInt32Array>(a_ip)->Value(0) == 0xc0000201U);
        } else {
            const uint8_t bytes[16] = {0x20, 1, 0x0d, 0xb8, 0, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
            assert(std::memcmp(std::static_pointer_cast<arrow::FixedSizeBinaryArray>(a_ip)->GetValue(0), bytes, 16) ==
                   0);
        }
        assert(!rows.GetColumnByName("ip_family"));
        return error;
    }
    std::shared_ptr<arrow::RecordBatch> batch;
    int error = 0;
    int calls = 0;

 private:
    std::shared_ptr<Budget> budget_;
};

template <typename Address>
void TestEncoder() {
    auto budget = std::make_shared<Budget>();
    arrow::ProxyMemoryPool counting(arrow::default_memory_pool());
    Emitter<Address> emitter(budget);
    npm::NpmHttp1FamilyResult<Address> session;
    session.observation_domain_id = 44;
    if constexpr (sizeof(Address) == 4) {
        session.a_ip = Address{{192, 0, 2, 1}};
        session.b_ip = Address{{198, 51, 100, 2}};
    } else {
        session.a_ip = Address{{0x20, 1, 0x0d, 0xb8, 0, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}};
        session.b_ip = Address{{0x20, 1, 0x0d, 0xb8, 0, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2}};
    }
    session.a_port = 53000;
    session.b_port = 80;
    auto& row = session.transaction;
    row.entity_instance_id = 9;
    row.session_id = 7;
    row.outcome = npm::NpmHttp1Outcome::kMatched;
    row.request_direction = npm::NpmPacketDirection::kAToB;
    row.response_direction = npm::NpmPacketDirection::kBToA;
    row.request.emplace();
    row.request->method = "GET";
    row.request->uri = "/a";
    row.request->complete_at_ns = 10;
    row.response.emplace();
    row.response->is_response = true;
    row.response->status_code = 200;
    row.response->complete_at_ns = 20;
    row.primary_label_id = 1001;
    row.request->fields[static_cast<size_t>(npm::NpmHttp1Field::kUri)] = {2, npm::NpmHttp1FieldStatus::kComplete};
    row.request->fields[static_cast<size_t>(npm::NpmHttp1Field::kUriQuery)] = {48000,
                                                                               npm::NpmHttp1FieldStatus::kNotSaved};
    row.request->labeling_enabled = true;
    row.request->labeling_complete = true;
    row.request->request_label_id = 2001;
    row.request->metrics = {30, 4, 34, 5, 12, 12, true, true};
    row.response->metrics = {40, 8, 62, 15, 30, 30, true, true};
    row.response->framing = npm::NpmHttp1Framing::kChunked;
    row.response->server = "test";
    row.response->fields[static_cast<size_t>(npm::NpmHttp1Field::kServer)] = {4, npm::NpmHttp1FieldStatus::kComplete};
    row.informational_bytes = 25;
    row.latency_ns = 10;
    row.observed_at_ns = 20;
    assert(npm::EmitNpmHttp1Transaction(session, budget, emitter, &counting) == 0);
    assert(counting.num_allocations() == 1 && counting.bytes_allocated() > 0);
    for (const auto& column : emitter.batch->columns())
        for (const auto& buffer : column->data()->buffers)
            if (buffer) assert(reinterpret_cast<uintptr_t>(buffer->data()) % 64 == 0);
    assert(budget->used == 0 && emitter.calls == 1);
    auto text = [&](const char* name) {
        return std::static_pointer_cast<arrow::StringArray>(emitter.batch->GetColumnByName(name))->GetString(0);
    };
    auto integer = [&](const char* name) {
        return std::static_pointer_cast<arrow::Int64Array>(emitter.batch->GetColumnByName(name))->Value(0);
    };
    auto count = [&](const char* name) {
        return std::static_pointer_cast<arrow::UInt64Array>(emitter.batch->GetColumnByName(name))->Value(0);
    };
    auto is_null = [&](const char* name) { return emitter.batch->GetColumnByName(name)->IsNull(0); };
    assert(text("uri") == "/a" && text("uri_query_status") == "not_saved" && is_null("uri_query"));
    assert(count("uri_query_length") == 48000 && text("server") == "test");
    assert(text("request_label_status") == "complete" && text("response_framing") == "chunked");
    assert(std::static_pointer_cast<arrow::UInt32Array>(emitter.batch->GetColumnByName("request_label_id"))->Value(0) ==
           2001);
    assert(count("request_body_bytes") == 4 && count("response_message_bytes") == 62 &&
           count("informational_bytes") == 25);
    assert(integer("request_duration_ns") == 7 && integer("response_duration_ns") == 15);
    assert(integer("transaction_duration_ns") == 25 && integer("response_wait_ns") == 3 && integer("latency_ns") == 10);
    emitter.error = EIO;
    assert(npm::EmitNpmHttp1Transaction(session, budget, emitter) == EIO);
    assert(budget->used == 0 && emitter.calls == 2 && counting.bytes_allocated() == 0);
    budget->limit = 1;
    assert(npm::EmitNpmHttp1Transaction(session, budget, emitter) == ENOSPC);
    assert(budget->used == 0 && emitter.calls == 2);
    budget->limit = 1024 * 1024;
    FailingPool pool;
    assert(npm::EmitNpmHttp1Transaction(session, budget, emitter, &pool) == ENOMEM);
    assert(budget->used == 0 && emitter.calls == 2);
    row.request->uri = std::string("\xff", 1);
    assert(npm::EmitNpmHttp1Transaction(session, budget, emitter) == EINVAL);
    assert(budget->used == 0 && emitter.calls == 2);
    emitter.error = 0;
    row.request->uri = "/a";
    row.request->uri_query = "x=12";
    row.request->fields[static_cast<size_t>(npm::NpmHttp1Field::kUriQuery)].status =
        npm::NpmHttp1FieldStatus::kTruncated;
    row.request->labeling_enabled = false;
    row.request->request_label_id.reset();
    assert(npm::EmitNpmHttp1Transaction(session, budget, emitter) == 0);
    assert(text("uri") == "/a" && text("uri_query") == "x=12" && text("uri_query_status") == "truncated");
    assert(text("request_label_status") == "disabled" && is_null("request_label_id"));
    row.request->fields[static_cast<size_t>(npm::NpmHttp1Field::kRequestHost)].status =
        npm::NpmHttp1FieldStatus::kTooLong;
    assert(npm::EmitNpmHttp1Transaction(session, budget, emitter) == 0);
    assert(text("request_host_status") == "too_long" && is_null("request_host_length"));
    row.outcome = npm::NpmHttp1Outcome::kIncomplete;
    row.incomplete_reason = npm::NpmHttp1IncompleteReason::kResponseStreamEnd;
    row.latency_ns.reset();
    row.response->metrics.complete = false;
    row.response->metrics.end_at_ns.reset();
    row.request->metrics.times_known = false;
    assert(npm::EmitNpmHttp1Transaction(session, budget, emitter) == 0);
    assert(text("outcome") == "incomplete" && is_null("transaction_duration_ns") && is_null("response_wait_ns"));
    assert(is_null("response_end_at_ns") && is_null("response_duration_ns") && is_null("request_duration_ns"));
    row.request.reset();
    row.request_direction.reset();
    row.outcome = npm::NpmHttp1Outcome::kResponseOnly;
    row.incomplete_reason = npm::NpmHttp1IncompleteReason::kNoPendingRequest;
    assert(npm::EmitNpmHttp1Transaction(session, budget, emitter) == 0);
    assert(text("uri_status") == "unavailable" && is_null("uri_length") && is_null("request_body_bytes"));
    assert(text("request_label_status") == "unavailable" && budget->used == 0);
    auto retained = std::static_pointer_cast<arrow::StringArray>(emitter.batch->GetColumnByName("uri_status"));
    emitter.batch.reset();
    session = {};
    assert(retained->ValidateFull().ok() && retained->GetString(0) == "unavailable");
}

}  // namespace

int main() {
    TestEncoder<flowsql::network::IPv4Address>();
    TestEncoder<flowsql::network::IPv6Address>();
}
