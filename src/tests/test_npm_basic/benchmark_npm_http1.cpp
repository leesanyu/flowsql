// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <arrow/api.h>
#include <operators/npm_basic/modules/http1/npm_http1_result_encoder.h>
#include <plugins/flow_labeling/flow_http_matcher.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <string>

// Count ordinary C++ new calls, separately from Arrow's explicit memory pool. These are not RSS or libc totals.
namespace allocations {
thread_local bool enabled = false;
thread_local uint64_t calls = 0, bytes = 0;
}  // namespace allocations
void* operator new(std::size_t bytes) {
    if (allocations::enabled) {
        ++allocations::calls;
        allocations::bytes += bytes;
    }
    if (void* pointer = std::malloc(bytes ? bytes : 1)) return pointer;
    throw std::bad_alloc();
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace npm = flowsql::npm;
namespace {
void Require(bool value) {
    if (!value) {
        std::fputs("HTTP benchmark invariant failed\n", stderr);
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
        return 0;
    }
    uint64_t rows = 0;
    int columns = 0;
};
// Request matching uses the production immutable kernel, without a DPDK/EAL startup in the timing interval.
class Matcher final : public flowsql::IFlowLabelMatcher {
 public:
    Matcher() {
        std::vector<flowsql::FlowHttpRule> rules;
        for (uint32_t i = 0; i < 64; ++i) {
            rules.push_back(
                {2000 + i,
                 static_cast<int32_t>(i + 1),
                 1001,
                 {{flowsql::FlowHttpField::kUriQuery, flowsql::FlowHttpOp::kContains, "needle-" + std::to_string(i)},
                  {flowsql::FlowHttpField::kUserAgent, flowsql::FlowHttpOp::kContains, "needle"}}});
        }
        program = flowsql::FlowHttpProgram::Compile(rules, 4 * 1024 * 1024);
        Require(bool(program));
    }
    flowsql::FlowHttpRequestPlan HttpRequestPlan() const noexcept override {
        return {program->Fields(), program->CursorBytes(), static_cast<uint32_t>(program->RuleCount())};
    }
    int CreateHttpRequestMatcher(uint32_t label, flowsql::IFlowHttpRequestMatcher** output) const override {
        *output = program->Create(label);
        return 0;
    }
    int ClassifyBatch(const flowsql::FlowLabelFacts*, uint32_t, uint32_t*) const override { return ENOTSUP; }
    bool FindLabel(uint32_t, flowsql::FlowPrimaryLabelView*) const override { return false; }
    void Release() noexcept override { delete this; }
    std::unique_ptr<flowsql::FlowHttpProgram> program;
};
struct CursorRelease {
    void operator()(flowsql::IFlowHttpRequestMatcher* cursor) const { cursor->Release(); }
};
uint64_t Saved(const npm::NpmHttp1MessageHead& head) {
    uint64_t count = head.method ? head.method->size() : 0;
    for (auto member : npm::kNpmHttp1TextMembers)
        if (head.*member) count += (head.*member)->size();
    return count;
}
int Data(npm::NpmHttp1TransactionTracker& tracker, npm::NpmPacketDirection direction, std::string_view data,
         std::vector<npm::NpmHttp1TransactionResult>* rows) {
    npm::NpmTcpStreamEvent event;
    event.kind = npm::NpmTcpStreamEventKind::kData;
    event.bytes = {reinterpret_cast<const uint8_t*>(data.data()), data.size()};
    event.captured_at_ns = direction == npm::NpmPacketDirection::kAToB ? 100 : 200;
    return tracker.OnStreamEvent(1, 1001, direction, npm::NpmTcpStreamOrigin::kSyn, event, 200, rows);
}
void Run(size_t query_payload, size_t ua_payload, bool save, bool match, bool chain, bool measured) {
    npm::NpmHttp1Config config;
    config.save_uri_query = save;
    config.request_labeling = match;
    const std::string query = "q=" + std::string(query_payload, 'x') + "needle-63";
    const std::string agent = std::string(ua_payload, 'a') + "needle";
    const std::string request =
        "GET /orders?" + query + " HTTP/1.1\r\nHost: api.example.com\r\nUser-Agent: " + agent + "\r\n\r\n";
    const std::string response = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
    const size_t iterations = measured ? (query_payload + ua_payload > 10000 ? 1000 : 5000) : 2;
    auto budget = std::make_shared<Budget>();
    Matcher matcher;
    npm::NpmHttp1TransactionTracker tracker(config, budget);
    Require(tracker.BindLabeling(match ? &matcher : nullptr) == 0);
    std::unique_ptr<flowsql::IFlowHttpRequestMatcher, CursorRelease> cursor(match ? matcher.program->Create(1001)
                                                                                  : nullptr);
    arrow::ProxyMemoryPool pool(arrow::default_memory_pool());
    Emitter emitter;
    std::vector<npm::NpmHttp1TransactionResult> rows;
    uint64_t saved = 0, saved_query = 0, retained = 0;
    allocations::calls = allocations::bytes = 0;
    allocations::enabled = true;
    const auto begin = std::chrono::steady_clock::now();
    for (size_t iteration = 0; iteration < iterations; ++iteration) {
        if (chain) {
            for (size_t offset = 0; offset < request.size(); offset += 1024)
                Require(Data(tracker, npm::NpmPacketDirection::kAToB, std::string_view(request).substr(offset, 1024),
                             &rows) == 0);
            Require(rows.empty());
            Require(Data(tracker, npm::NpmPacketDirection::kBToA, response, &rows) == 0 && rows.size() == 1);
            saved = Saved(*rows[0].request);
            saved_query = rows[0].request->uri_query ? rows[0].request->uri_query->size() : 0;
            if (match) Require(rows[0].request->request_label_id == 2063);
            npm::NpmHttp1Result4 family;
            family.a_ip = {{192, 0, 2, 1}};
            family.b_ip = {{198, 51, 100, 2}};
            family.a_port = 45000;
            family.b_port = 80;
            family.observation_domain_id = 77;
            family.transaction = std::move(rows[0]);
            Require(npm::EmitNpmHttp1Transaction(family, budget, emitter, &pool) == 0);
            tracker.ReleaseResults(&rows);
        } else {
            npm::NpmHttp1Framer framer(config, cursor.get());
            std::vector<npm::NpmHttp1FramedMessage> messages;
            for (size_t offset = 0; offset < request.size(); offset += 1024) {
                Require(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, std::string_view(request).substr(offset, 1024),
                                       100, &messages) == npm::NpmHttp1FramerError::kNone);
                retained = std::max<uint64_t>(retained, framer.RetainedBytes());
            }
            Require(messages.size() == 2 && messages.back().body_complete);
            saved = Saved(messages[0].head);
            saved_query = messages[0].head.uri_query ? messages[0].head.uri_query->size() : 0;
            if (match) Require(messages[0].head.request_label_id == 2063);
        }
    }
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - begin).count();
    allocations::enabled = false;
    const auto calls = allocations::calls, bytes = allocations::bytes;
    tracker.Abort();
    Require(budget->used == 0 && pool.bytes_allocated() == 0);
    if (chain) Require(emitter.rows == iterations);
    if (measured) {
        const double ns = double(elapsed) / iterations;
        std::printf(
            "{\"variant\":\"current\",\"stage\":\"%s\",\"query_payload\":%zu,\"ua_payload\":%zu,"
            "\"save_query\":%s,\"rules\":%d,\"iterations\":%zu,\"scanned_bytes\":%zu,\"query_bytes\":%zu,"
            "\"saved_query_bytes\":%llu,\"saved_text_bytes\":%llu,\"sampled_framer_text_max\":%llu,"
            "\"cpp_new_calls_per_request\":%.3f,\"cpp_new_bytes_per_request\":%.3f,"
            "\"arrow_allocations_per_request\":%.3f,\"arrow_allocated_bytes_per_request\":%.3f,"
            "\"budget_peak\":%llu,\"budget_after_abort\":%llu,\"schema_columns\":%d,"
            "\"ns_per_request\":%.2f,\"requests_per_second\":%.2f,\"scanned_mb_per_second\":%.2f}\n",
            chain ? "stream_transaction_arrow" : "parse", query_payload, ua_payload, save ? "true" : "false",
            match ? 64 : 0, iterations, request.size() + (chain ? response.size() : 0), query.size(),
            static_cast<unsigned long long>(saved_query), static_cast<unsigned long long>(saved),
            static_cast<unsigned long long>(retained), double(calls) / iterations, double(bytes) / iterations,
            double(pool.num_allocations()) / iterations, double(pool.total_bytes_allocated()) / iterations,
            static_cast<unsigned long long>(budget->peak), static_cast<unsigned long long>(budget->used),
            emitter.columns, ns, 1e9 / ns, (request.size() + (chain ? response.size() : 0)) * 1e3 / ns);
    }
}
}  // namespace
int main() {
    for (auto [query, agent] : {std::pair<size_t, size_t>{32, 64}, {4096, 1024}, {48000, 1024}, {32, 48000}})
        for (bool save : {false, true})
            for (bool match : {false, true})
                for (bool chain : {false, true}) {
                    Run(query, agent, save, match, chain, false);
                    Run(query, agent, save, match, chain, true);
                }
}
