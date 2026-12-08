// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <plugins/flow_labeling/flow_http_matcher.h>

#include <cassert>
#include <string>

using namespace flowsql;
namespace {
using Field = FlowHttpField;
using Op = FlowHttpOp;
struct CursorOwner {
    IFlowHttpRequestMatcher* cursor;
    ~CursorOwner() { cursor->Release(); }
};
void Feed(IFlowHttpRequestMatcher* cursor, Field field, std::string_view text, size_t chunk = 1) {
    for (size_t i = 0; i < text.size(); i += chunk) cursor->Append(field, text.substr(i, chunk));
    cursor->End(field, text.size());
}
void TestOperators() {
    for (auto op : {Op::kEq, Op::kPrefix, Op::kContains, Op::kDomainSuffix}) {
        const Field field = op == Op::kDomainSuffix ? Field::kHost : Field::kUri;
        auto program = FlowHttpProgram::Compile({{7, 10, 0, {{field, op, "example.com"}}}}, 1024 * 1024);
        assert(program && program->RuleCount() == 1 && program->Fields() == (1ULL << static_cast<int>(field)));
        CursorOwner owner{program->Create(100)};
        auto* cursor = owner.cursor;
        for (const std::string text :
             {"", "example.com", "example.com/path", "a.example.com", "notexample.com", "other"}) {
            cursor->Reset();
            Feed(cursor, field, text);
            const bool match = op == Op::kEq         ? text == "example.com"
                               : op == Op::kPrefix   ? text.rfind("example.com", 0) == 0
                               : op == Op::kContains ? text.find("example.com") != std::string::npos
                                                     : text == "example.com" || text == "a.example.com";
            assert(cursor->Finish().complete && cursor->Finish().label_id == (match ? 7u : 0u));
        }
        cursor->Reset();
        cursor->Invalidate(field);
        assert(!cursor->Finish().complete && cursor->Finish().label_id == 0);
    }
    for (auto op : {Op::kExists, Op::kAbsent}) {
        auto program = FlowHttpProgram::Compile({{9, 1, 0, {{Field::kUriQuery, op, ""}}}}, 1024 * 1024);
        CursorOwner owner{program->Create(1)};
        assert(owner.cursor->Finish().label_id == (op == Op::kAbsent ? 9u : 0u));
        Feed(owner.cursor, Field::kUriQuery, "");
        assert(owner.cursor->Finish().label_id == (op == Op::kExists ? 9u : 0u));
    }
    for (auto op : {Op::kEq, Op::kPrefix, Op::kContains}) {
        auto program = FlowHttpProgram::Compile({{3, 1, 0, {{Field::kUriQuery, op, ""}}}}, 1024 * 1024);
        CursorOwner owner{program->Create(1)};
        assert(owner.cursor->Finish().label_id == 0);
        Feed(owner.cursor, Field::kUriQuery, "");
        assert(owner.cursor->Finish().label_id == 3);
        owner.cursor->Reset();
        Feed(owner.cursor, Field::kUriQuery, "a");
        assert(owner.cursor->Finish().label_id == (op == Op::kEq ? 0u : 3u));
    }
}
void TestOverlapsAndIsolation() {
    const std::vector<FlowHttpRule> rules = {
        {1, 10, 100, {{Field::kUriQuery, Op::kContains, "ababa"}, {Field::kUserAgent, Op::kPrefix, "agent"}}},
        {2, 20, 100, {{Field::kUriQuery, Op::kContains, "baba"}}},
        {3, 30, 200, {{Field::kUriQuery, Op::kContains, "ababa"}}},
        {4, 40, 0, {{Field::kUriQuery, Op::kEq, "abababa"}}}};
    auto program = FlowHttpProgram::Compile(rules, 1024 * 1024);
    assert(program && program->RetainedBytes() < 1024 * 1024 && program->CursorBytes() < 8192);
    CursorOwner first{program->Create(100)}, second{program->Create(200)};
    const std::string input = std::string(48000, 'x') + "abababa";
    for (size_t chunk : {size_t{1}, size_t{7}, input.size()}) {
        first.cursor->Reset();
        Feed(first.cursor, Field::kUriQuery, input, chunk);
        Feed(first.cursor, Field::kUserAgent, "agent test");
        assert(first.cursor->Finish().label_id == 2);
    }
    assert(second.cursor->Finish().label_id == 0);
    Feed(second.cursor, Field::kUriQuery, input, 13);
    assert(second.cursor->Finish().label_id == 3);
    first.cursor->Reset();
    Feed(first.cursor, Field::kUriQuery, "abababa");
    assert(first.cursor->Finish().label_id == 4);
    first.cursor->Reset();
    Feed(first.cursor, Field::kUriQuery, "different");
    assert(first.cursor->Finish().label_id == 0);
    assert(!FlowHttpProgram::Compile(rules, 1));
}
void TestTrailingOwsAndAmbiguity() {
    auto program = FlowHttpProgram::Compile({{1, 10, 0, {{Field::kUserAgent, Op::kEq, "agent"}}},
                                             {2, 20, 0, {{Field::kUserAgent, Op::kContains, "  "}}},
                                             {3, 30, 77, {{Field::kHost, Op::kExists, ""}}}},
                                            1024 * 1024);
    CursorOwner owner{program->Create(10)};
    owner.cursor->Append(Field::kUserAgent, "agent  ");
    owner.cursor->End(Field::kUserAgent, 5);
    assert(owner.cursor->Finish().label_id == 1);
    owner.cursor->Invalidate(
        Field::kHost);  // A field used only by a different flow's rules does not poison this request.
    assert(owner.cursor->Finish().complete && owner.cursor->Finish().label_id == 1);
    owner.cursor->Invalidate(Field::kUserAgent);
    assert(!owner.cursor->Finish().complete);
}
}  // namespace
int main() {
    TestOperators();
    TestOverlapsAndIsolation();
    TestTrailingOwsAndAmbiguity();
}
