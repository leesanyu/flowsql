// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <operators/npm_basic/modules/http1/npm_http1_transactions.h>
#include <common/loader.hpp>

#include <cassert>
#include <cerrno>
#include <memory>
#include <string>

namespace npm = flowsql::npm;
namespace {
class PluginOwner {
 public:
    explicit PluginOwner(const char* library) : loader_(flowsql::PluginLoader::Single()) {
        const char* plugins[] = {library};
        assert(loader_->Load(flowsql::get_absolute_process_path(), plugins, nullptr, 1) == 0);
        assert(loader_->StartAll() == 0);
    }
    ~PluginOwner() {
        loader_->StopAll();
        assert(loader_->Unload() == 0);
    }
    flowsql::IFlowLabelingProvider* Provider() {
        return static_cast<flowsql::IFlowLabelingProvider*>(loader_->First(flowsql::IID_FLOW_LABELING_PROVIDER));
    }

 private:
    flowsql::PluginLoader* loader_;
};
struct MatcherRelease {
    void operator()(flowsql::IFlowLabelMatcher* matcher) const noexcept { matcher->Release(); }
};
class Budget final : public npm::INpmTaskBudget {
 public:
    npm::NpmBudgetError Reserve(npm::NpmBudgetCategory, uint64_t bytes) override {
        if (bytes > limit - used) return npm::NpmBudgetError::kTrackedLimitExceeded;
        used += bytes;
        peak = std::max(peak, used);
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetError Release(npm::NpmBudgetCategory, uint64_t bytes) override {
        assert(bytes <= used);
        used -= bytes;
        return npm::NpmBudgetError::kNone;
    }
    npm::NpmBudgetUsage Usage() const override { return {0, used, 0, 0}; }
    uint64_t used = 0, peak = 0, limit = 2 * 1024 * 1024;
};
const char* kRules = R"(api_version: flowsql.io/flow-labeling
kind: FlowLabelingSet
spec:
  engine:
    type: dpdk-acl
    categories: 1
    algorithm: scalar
    numa_socket_id: any
    max_runtime_bytes: 4194304
    limits:
      max_labels: 16
      max_logical_rules: 16
      max_compiled_rules: 32
      max_expanded_fields: 64
      reject_duplicate_label_priorities: true
  labels:
    - {id: 1001, priority: 10, name: web, scope: flow}
    - {id: 2001, priority: 30, name: query, scope: http_request}
    - {id: 2002, priority: 20, name: orders, scope: http_request}
  rules:
    - {id: web-flow, label_id: 1001, direction: bidirectional, match_all: true}
    - id: query-request
      label_id: 2001
      matches:
        - {field: flow.primary_label_id, op: eq, value: 1001}
        - {field: http.request.uri_query, op: contains, value: tail}
    - id: orders-request
      label_id: 2002
      matches:
        - {field: http.request.uri, op: prefix, value: /orders}
        - {field: http.request.user_agent, op: contains, value: needle}
)";
int Data(npm::NpmHttp1TransactionTracker& tracker, npm::NpmPacketDirection direction, std::string_view bytes,
         std::vector<npm::NpmHttp1TransactionResult>* rows) {
    npm::NpmTcpStreamEvent event;
    event.kind = npm::NpmTcpStreamEventKind::kData;
    event.bytes = {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()};
    event.captured_at_ns = direction == npm::NpmPacketDirection::kAToB ? 10 : 20;
    return tracker.OnStreamEvent(1, 1001, direction, npm::NpmTcpStreamOrigin::kSyn, event, 20, rows);
}
void TestRequests(flowsql::IFlowLabelMatcher* matcher) {
    for (bool save : {false, true}) {
        auto budget = std::make_shared<Budget>();
        npm::NpmHttp1Config config;
        config.request_labeling = true;
        config.save_uri_query = save;
        config.max_uri_query_bytes = 4;
        config.max_field_bytes = 16;
        npm::NpmHttp1TransactionTracker tracker(config, budget);
        assert(tracker.BindLabeling(nullptr) == ENOTSUP);
        assert(tracker.BindLabeling(matcher) == 0);
        std::vector<npm::NpmHttp1TransactionResult> rows;
        const std::string query(48000, 'x');
        const std::string first = "GET /other?" + query + "tail HTTP/1.1\r\nHost: example.com\r\n\r\n";
        const std::string second =
            "GET /orders?" + query + " HTTP/1.1\r\nUser-Agent: " + std::string(2000, 'a') + "needle\r\n\r\n";
        assert(Data(tracker, npm::NpmPacketDirection::kAToB, first + second, &rows) == 0);
        assert(rows.empty() && budget->peak < budget->limit);
        assert(Data(tracker, npm::NpmPacketDirection::kBToA,
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\nHTTP/1.1 201 OK\r\nContent-Length: 0\r\n\r\n",
                    &rows) == 0);
        assert(rows.size() == 2 && rows[0].request->request_label_id == 2001 &&
               rows[1].request->request_label_id == 2002);
        assert(rows[0].primary_label_id == 1001 && rows[1].primary_label_id == 1001);
        assert(rows[0].request->uri == "/other" && rows[1].request->uri == "/orders");
        assert(rows[0].request->labeling_enabled && rows[0].request->labeling_complete);
        for (const auto& row : rows) {
            const auto& info = row.request->fields[static_cast<size_t>(npm::NpmHttp1Field::kUriQuery)];
            assert(info.status == (save ? npm::NpmHttp1FieldStatus::kTruncated : npm::NpmHttp1FieldStatus::kNotSaved));
            if (save)
                assert(row.request->uri_query == "xxxx");
            else
                assert(!row.request->uri_query);
        }
        tracker.ReleaseResults(&rows);
        assert(tracker.OnSessionEnd(1, npm::NpmSessionEndReason::kEof, 30, &rows) == 0 && budget->used == 0);
        npm::NpmHttp1TransactionTracker cancelled(config, budget);
        assert(cancelled.BindLabeling(matcher) == 0);
        assert(Data(cancelled, npm::NpmPacketDirection::kAToB, first, &rows) == 0);
        cancelled.Abort();
        assert(budget->used == 0);
        budget->limit = matcher->HttpRequestPlan().cursor_bytes;
        npm::NpmHttp1TransactionTracker rejected(config, budget);
        assert(rejected.BindLabeling(matcher) == 0);
        assert(Data(rejected, npm::NpmPacketDirection::kAToB, first, &rows) == ENOSPC);
        rejected.Abort();
        assert(budget->used == 0);
    }
}
}  // namespace
int main(int argc, char** argv) {
    assert(argc == 2);
    PluginOwner plugin(argv[1]);
    flowsql::ConfigChannelSnapshot snapshot;
    snapshot.format = "yaml";
    snapshot.schema_id = "flowsql.io/flow-labeling";
    snapshot.content = std::make_shared<const std::string>(kRules);
    snapshot.content_bytes = snapshot.content->size();
    flowsql::FlowLabelingCompileRequest request;
    request.snapshot = &snapshot;
    request.reserved_module_state_bytes = 64 * 1024 * 1024;
    request.max_labels = 16;
    request.max_logical_rules = 16;
    request.max_compiled_rules = 32;
    flowsql::IFlowLabelMatcher* raw = nullptr;
    flowsql::FlowLabelingDiagnostic diagnostic;
    assert(plugin.Provider()->CreateMatcher(request, &raw, &diagnostic) == flowsql::FlowLabelingError::kNone);
    std::unique_ptr<flowsql::IFlowLabelMatcher, MatcherRelease> matcher(raw);
    TestRequests(matcher.get());
}
