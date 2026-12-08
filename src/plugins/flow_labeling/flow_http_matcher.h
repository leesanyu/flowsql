// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef FLOWSQL_FLOW_HTTP_MATCHER_H_
#define FLOWSQL_FLOW_HTTP_MATCHER_H_

#include <framework/interfaces/iflow_http_request.h>

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace flowsql {

enum class FlowHttpOp : uint8_t { kEq, kPrefix, kContains, kDomainSuffix, kExists, kAbsent };
struct FlowHttpPredicate {
    FlowHttpField field = FlowHttpField::kUri;
    FlowHttpOp op = FlowHttpOp::kEq;
    std::string value;
};
struct FlowHttpRule {
    uint32_t label_id = 0;
    int32_t priority = 0;
    uint32_t flow_label_id = 0;  // Zero means no flow-label restriction.
    std::vector<FlowHttpPredicate> predicates;
};

/** Immutable task-owned program. Cursors must be released before the program. */
class FlowHttpProgram final {
 public:
    /** Typed input was validated at the configuration boundary. Null means the compile budget is insufficient. */
    static std::unique_ptr<FlowHttpProgram> Compile(const std::vector<FlowHttpRule>& rules, uint64_t max_bytes);
    IFlowHttpRequestMatcher* Create(uint32_t flow_label_id) const;
    uint64_t RetainedBytes() const noexcept;
    uint64_t CursorBytes() const noexcept;
    uint64_t Fields() const noexcept { return fields_; }
    size_t RuleCount() const noexcept { return rules_.size(); }

 private:
    class Cursor;
    struct Edge {
        unsigned char byte;
        uint32_t node;
    };
    struct Node {
        std::vector<Edge> edges;
        uint32_t failure = 0;
        uint32_t output = 0;
        uint32_t pattern = UINT32_MAX;
    };
    struct Automaton {
        std::vector<Node> nodes;
        std::array<uint32_t, 256> roots{};
        uint32_t Step(uint32_t node, unsigned char byte) const noexcept;
    };
    struct Predicate {
        FlowHttpField field;
        FlowHttpOp op;
        uint32_t pattern = UINT32_MAX;
        uint32_t suffix = UINT32_MAX;
        uint64_t length = 0;
    };
    struct Rule {
        uint32_t label_id;
        int32_t priority;
        uint32_t flow_label_id;
        std::vector<Predicate> predicates;
    };
    uint32_t AddPattern(FlowHttpField field, std::string_view pattern);
    void BuildFailures();

    std::array<Automaton, static_cast<size_t>(FlowHttpField::kCount)> automata_;
    std::vector<Rule> rules_;
    uint32_t patterns_ = 0;
    uint64_t fields_ = 0;
};

}  // namespace flowsql
#endif
