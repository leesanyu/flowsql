// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "flow_http_matcher.h"

#include <algorithm>
#include <cassert>
#include <limits>

namespace flowsql {
namespace {
constexpr size_t Index(FlowHttpField field) { return static_cast<size_t>(field); }
constexpr uint32_t kNone = UINT32_MAX;
}  // namespace

class FlowHttpProgram::Cursor final : public IFlowHttpRequestMatcher {
 public:
    Cursor(const FlowHttpProgram& program, uint32_t flow_label)
        : program_(program), flow_label_(flow_label), hits_(program.patterns_) {}
    void Reset() noexcept override {
        fields_ = {};
        std::fill(hits_.begin(), hits_.end(), Hit{});
    }
    void Append(FlowHttpField field, std::string_view bytes) noexcept override {
        const auto index = Index(field);
        if (!(program_.fields_ & (1ULL << index))) return;
        auto& state = fields_[index];
        const auto& automaton = program_.automata_[index];
        if (automaton.nodes.size() == 1) return;
        for (unsigned char byte : bytes) {
            ++state.position;
            state.node = automaton.Step(state.node, byte);
            uint32_t node = state.node;
            while (node) {
                const auto& entry = automaton.nodes[node];
                if (entry.pattern != kNone) {
                    auto& hit = hits_[entry.pattern];
                    if (hit.first == UINT64_MAX) hit.first = state.position;
                    hit.last = state.position;
                }
                node = entry.output;
            }
        }
    }
    void End(FlowHttpField field, uint64_t length) noexcept override {
        auto& state = fields_[Index(field)];
        state.present = true;
        state.length = length;
    }
    void Invalidate(FlowHttpField field) noexcept override { fields_[Index(field)].invalid = true; }
    FlowHttpLabelResult Finish() const noexcept override {
        bool uncertain = false;
        for (const auto& rule : program_.rules_) {
            if (rule.flow_label_id && rule.flow_label_id != flow_label_) continue;
            bool match = true, unknown = false;
            for (const auto& predicate : rule.predicates) {
                const auto& state = fields_[Index(predicate.field)];
                if (state.invalid) {
                    unknown = true;
                    continue;
                }
                if (!Matches(predicate, state)) {
                    match = false;
                    break;
                }
            }
            if (!match) continue;
            if (unknown) {
                uncertain = true;
                continue;
            }
            if (uncertain) return {0, false};
            return {rule.label_id, true};
        }
        return {0, !uncertain};
    }
    void Release() noexcept override { delete this; }
    struct Hit {
        uint64_t first = UINT64_MAX;
        uint64_t last = 0;
    };

 private:
    struct State {
        uint32_t node = 0;
        uint64_t position = 0;
        uint64_t length = 0;
        bool present = false;
        bool invalid = false;
    };
    bool Matches(const Predicate& predicate, const State& state) const noexcept {
        if (predicate.op == FlowHttpOp::kAbsent) return !state.present;
        if (!state.present) return false;
        if (predicate.op == FlowHttpOp::kExists) return true;
        if (predicate.length == 0) return predicate.op != FlowHttpOp::kEq || state.length == 0;
        const auto& hit = hits_[predicate.pattern];
        switch (predicate.op) {
            case FlowHttpOp::kEq:
                return state.length == predicate.length && hit.first == predicate.length;
            case FlowHttpOp::kPrefix:
                return state.length >= predicate.length && hit.first == predicate.length;
            case FlowHttpOp::kContains:
                return hit.first <= state.length;
            case FlowHttpOp::kDomainSuffix:
                return (state.length == predicate.length && hit.first == state.length) ||
                       (state.length > predicate.length && hits_[predicate.suffix].last == state.length);
            case FlowHttpOp::kExists:
            case FlowHttpOp::kAbsent:
                break;
        }
        return false;
    }
    const FlowHttpProgram& program_;
    uint32_t flow_label_;
    std::array<State, static_cast<size_t>(FlowHttpField::kCount)> fields_{};
    std::vector<Hit> hits_;
};

uint32_t FlowHttpProgram::Automaton::Step(uint32_t node, unsigned char byte) const noexcept {
    while (node) {
        const auto& edges = nodes[node].edges;
        const auto found = std::lower_bound(edges.begin(), edges.end(), byte,
                                            [](const Edge& edge, unsigned char value) { return edge.byte < value; });
        if (found != edges.end() && found->byte == byte) return found->node;
        node = nodes[node].failure;
    }
    return roots[byte];
}

uint32_t FlowHttpProgram::AddPattern(FlowHttpField field, std::string_view pattern) {
    auto& automaton = automata_[Index(field)];
    auto& nodes = automaton.nodes;
    uint32_t node = 0;
    for (unsigned char byte : pattern) {
        auto& edges = nodes[node].edges;
        const auto found =
            std::find_if(edges.begin(), edges.end(), [byte](const Edge& edge) { return edge.byte == byte; });
        if (found != edges.end())
            node = found->node;
        else {
            const uint32_t next = static_cast<uint32_t>(nodes.size());
            edges.push_back({byte, next});
            nodes.emplace_back();
            node = next;
        }
    }
    if (nodes[node].pattern == kNone) nodes[node].pattern = patterns_++;
    return nodes[node].pattern;
}

void FlowHttpProgram::BuildFailures() {
    for (auto& automaton : automata_) {
        auto& nodes = automaton.nodes;
        if (nodes.empty()) continue;
        for (auto& node : nodes)
            std::sort(node.edges.begin(), node.edges.end(),
                      [](const Edge& a, const Edge& b) { return a.byte < b.byte; });
        std::vector<uint32_t> queue;
        queue.reserve(nodes.size());
        for (const auto& edge : nodes[0].edges) {
            automaton.roots[edge.byte] = edge.node;
            queue.push_back(edge.node);
        }
        for (size_t i = 0; i < queue.size(); ++i) {
            const uint32_t parent = queue[i];
            for (const auto& edge : nodes[parent].edges) {
                const auto failure = automaton.Step(nodes[parent].failure, edge.byte);
                nodes[edge.node].failure = failure;
                nodes[edge.node].output = nodes[failure].pattern != kNone ? failure : nodes[failure].output;
                queue.push_back(edge.node);
            }
        }
    }
}

std::unique_ptr<FlowHttpProgram> FlowHttpProgram::Compile(const std::vector<FlowHttpRule>& rules, uint64_t max_bytes) {
    // Bound peak construction memory before allocating tries; edges/nodes may grow geometrically.
    uint64_t estimate = sizeof(FlowHttpProgram) + rules.size() * sizeof(Rule);
    for (const auto& rule : rules) {
        estimate += rule.predicates.size() * sizeof(Predicate);
        for (const auto& predicate : rule.predicates) {
            estimate += (2ULL * predicate.value.size() + 2) * (2 * sizeof(Node) + 2 * sizeof(Edge) + sizeof(uint32_t));
            if (estimate > max_bytes) return {};
        }
    }
    if (estimate > max_bytes) return {};
    auto program = std::unique_ptr<FlowHttpProgram>(new FlowHttpProgram);
    program->rules_.reserve(rules.size());
    for (const auto& raw : rules) {
        Rule rule{raw.label_id, raw.priority, raw.flow_label_id, {}};
        rule.predicates.reserve(raw.predicates.size());
        for (const auto& raw_predicate : raw.predicates) {
            const auto field = raw_predicate.field;
            auto& automaton = program->automata_[Index(field)];
            if (automaton.nodes.empty()) automaton.nodes.emplace_back();
            program->fields_ |= 1ULL << Index(field);
            Predicate predicate{field, raw_predicate.op, kNone, kNone, raw_predicate.value.size()};
            if (!raw_predicate.value.empty()) {
                predicate.pattern = program->AddPattern(field, raw_predicate.value);
                if (predicate.op == FlowHttpOp::kDomainSuffix)
                    predicate.suffix = program->AddPattern(field, "." + raw_predicate.value);
            }
            rule.predicates.push_back(predicate);
        }
        program->rules_.push_back(std::move(rule));
    }
    std::sort(program->rules_.begin(), program->rules_.end(),
              [](const Rule& a, const Rule& b) { return a.priority > b.priority; });
    program->BuildFailures();
    assert(program->RetainedBytes() <= max_bytes);
    return program;
}

IFlowHttpRequestMatcher* FlowHttpProgram::Create(uint32_t flow_label_id) const {
    return new Cursor(*this, flow_label_id);
}
uint64_t FlowHttpProgram::CursorBytes() const noexcept { return sizeof(Cursor) + patterns_ * sizeof(Cursor::Hit); }
uint64_t FlowHttpProgram::RetainedBytes() const noexcept {
    uint64_t bytes = sizeof(*this) + rules_.capacity() * sizeof(Rule);
    for (const auto& rule : rules_) bytes += rule.predicates.capacity() * sizeof(Predicate);
    for (const auto& automaton : automata_) {
        bytes += automaton.nodes.capacity() * sizeof(Node);
        for (const auto& node : automaton.nodes) bytes += node.edges.capacity() * sizeof(Edge);
    }
    return bytes;
}

}  // namespace flowsql
