// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <operators/npm_basic/modules/http1/npm_http1_framer.h>

#include <cassert>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace npm = flowsql::npm;
using Error = npm::NpmHttp1FramerError;

namespace {

npm::NpmHttp1Config Config(uint32_t limit) {
    npm::NpmHttp1Config config;
    config.max_header_bytes = limit;
    return config;
}

std::vector<npm::NpmHttp1FramedMessage> Feed(std::string_view input, size_t chunk_size, bool response_to_head = false) {
    npm::NpmHttp1Framer framer(Config(65536));
    std::vector<npm::NpmHttp1FramedMessage> messages;
    for (size_t index = 0; index < input.size(); index += chunk_size) {
        std::string owner(input.substr(index, chunk_size));
        assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, owner, static_cast<int64_t>(index + 1), &messages,
                              [response_to_head] { return npm::NpmHttp1ResponseContext{response_to_head, false}; }) ==
               Error::kNone);
        owner.assign(owner.size(), 'x');
        assert(framer.RetainedBytes() <= 65536);
    }
    assert(framer.OnEnd(npm::NpmTcpStreamEndReason::kFin, &messages) == Error::kNone);
    std::vector<npm::NpmHttp1FramedMessage> combined;
    for (auto& message : messages) {
        if (message.headers_complete) {
            combined.push_back(std::move(message));
        } else {
            assert(message.body_complete && !combined.empty());
            assert(message.message_id == combined.back().message_id);
            combined.back().body_complete = true;
        }
    }
    return combined;
}

void TestBoundaries() {
    const std::string request = "POST /a%25 HTTP/1.1\r\nHost: Example.COM\r\nContent-Length: 5\r\n\r\nGET /";
    const std::string next = "GET /next HTTP/1.0\r\n\r\n";
    const std::string input = request + next;
    for (size_t chunk : {size_t{1}, size_t{2}, size_t{7}, input.size()}) {
        const auto messages = Feed(input, chunk);
        assert(messages.size() == 2);
        assert(messages[0].head.method == "POST" && messages[0].head.uri == "/a%25");
        assert(messages[0].head.host == "Example.COM");
        assert(messages[0].head.framing == npm::NpmHttp1Framing::kContentLength);
        assert(messages[0].body_complete);
        assert(messages[1].head.method == "GET" && messages[1].head.uri == "/next");
        assert(messages[1].head.version == npm::NpmHttp1Version::k10);
        assert(messages[1].head.framing == npm::NpmHttp1Framing::kNoBody);
    }
    const std::string chunked =
        "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
        "4;foo=bar;note=\"x\\\"y\"\r\nGET!\r\n0\r\nX-End: ok\r\n\r\nGET /next HTTP/1.1\r\n\r\n";
    for (size_t chunk : {size_t{1}, size_t{3}, chunked.size()}) {
        const auto messages = Feed(chunked, chunk);
        assert(messages.size() == 2);
        assert(messages[0].head.framing == npm::NpmHttp1Framing::kChunked);
        assert(messages[1].head.method == "GET" && messages[1].head.uri == "/next");
    }
    const auto no_body = Feed(
        "HTTP/1.1 204 No Content\r\nContent-Length: 9\r\n\r\nHTTP/1.1 205 Reset Content\r\n\r\nHTTP/1.1 304\r\n\r\n",
        1);
    assert(no_body.size() == 3 && no_body[0].head.status_code == 204 && no_body[1].head.status_code == 205 &&
           no_body[2].head.status_code == 304);
    const auto head_response = Feed("HTTP/1.1 200 OK\r\nContent-Length: 99\r\n\r\nHTTP/1.1 201\r\n\r\n", 2, true);
    assert(head_response.size() == 2 && head_response[0].head.framing == npm::NpmHttp1Framing::kNoBody);
    const auto close_response = Feed("HTTP/1.0 200 OK\r\n\r\nGET / HTTP/1.1\r\n\r\n", 1);
    assert(close_response.size() == 1 && close_response[0].body_complete);
    assert(close_response[0].head.framing == npm::NpmHttp1Framing::kCloseDelimited);
    for (const auto& response : {std::string("HTTP/1.1 101 Switching Protocols\r\n\r\n"),
                                 std::string("HTTP/1.1 200 Connection Established\r\n\r\n")}) {
        npm::NpmHttp1Framer tunnel(Config(1024));
        std::vector<npm::NpmHttp1FramedMessage> messages;
        const bool connect = response.find("200") != std::string::npos;
        assert(tunnel.Consume(npm::NpmTcpStreamOrigin::kSyn, response + "not HTTP tunnel bytes", 1, &messages,
                              [connect] { return npm::NpmHttp1ResponseContext{false, connect}; }) == Error::kNone);
        assert(messages.size() == 2 && messages[0].headers_complete && messages[1].body_complete);
        assert(messages[0].message_id == messages[1].message_id);
        assert(messages[0].head.framing == npm::NpmHttp1Framing::kNoBody);
        assert(tunnel.OnEnd(npm::NpmTcpStreamEndReason::kFin, &messages) == Error::kNone);
    }
}

void TestStreamEvents() {
    npm::NpmHttp1Framer framer(Config(1024));
    std::vector<npm::NpmHttp1FramedMessage> messages;
    std::string first = "GET / HTTP/1.1\r\nHo";
    npm::NpmTcpStreamEvent event;
    event.kind = npm::NpmTcpStreamEventKind::kData;
    event.bytes = {reinterpret_cast<const uint8_t*>(first.data()), first.size()};
    event.captured_at_ns = 10;
    assert(framer.Consume(event, npm::NpmTcpStreamOrigin::kSyn, &messages) == Error::kNone);
    first.assign(first.size(), 'x');
    std::string second = "st: test\r\n\r\n";
    event.bytes = {reinterpret_cast<const uint8_t*>(second.data()), second.size()};
    event.captured_at_ns = 20;
    assert(framer.Consume(event, npm::NpmTcpStreamOrigin::kSyn, &messages) == Error::kNone);
    assert(messages.size() == 2 && messages[0].head.host == "test" && messages[1].body_complete);
    assert(messages[0].head.complete_at_ns == 20);
    event.kind = npm::NpmTcpStreamEventKind::kGap;
    event.bytes = {};
    assert(framer.Consume(event, npm::NpmTcpStreamOrigin::kSyn, &messages) == Error::kGap);
    event.kind = npm::NpmTcpStreamEventKind::kEnd;
    event.end_reason = npm::NpmTcpStreamEndReason::kFin;
    assert(framer.Consume(event, npm::NpmTcpStreamOrigin::kSyn, &messages) == Error::kNone);
    assert(framer.Disabled());
}

void TestTimesAndOwnership() {
    npm::NpmHttp1Framer framer(Config(1024));
    std::vector<npm::NpmHttp1FramedMessage> messages;
    std::string first = "GET / HTTP/1.1\r\nHost: ex";
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, first, 100, &messages) == Error::kNone);
    first.clear();
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, "ample\r\n\r\n", 90, &messages) == Error::kNone);
    assert(messages.size() == 2 && messages[0].head.host == "example" && messages[1].body_complete);
    assert(messages[0].head.complete_at_ns == 100);
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, "GET /2 HTTP/1.1\r\n", std::nullopt, &messages) ==
           Error::kNone);
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, "\r\n", 200, &messages) == Error::kNone);
    assert(messages.size() == 4 && !messages[2].head.complete_at_ns && messages[3].body_complete);
}

void TestHeaderBeforeBody() {
    npm::NpmHttp1Framer framer(Config(1024));
    std::vector<npm::NpmHttp1FramedMessage> messages;
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, "POST / HTTP/1.1\r\nContent-Length: 4\r\n\r\nAB", 10,
                          &messages) == Error::kNone);
    assert(messages.size() == 1 && messages[0].headers_complete && !messages[0].body_complete);
    assert(messages[0].head.method == "POST" && messages[0].head.complete_at_ns == 10);
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, "CDGET / HTTP/1.1\r\n\r\n", 20, &messages) == Error::kNone);
    assert(messages.size() == 4);
    assert(messages[1].body_complete && messages[1].message_id == messages[0].message_id);
    assert(messages[2].head.method == "GET" && messages[2].message_id != messages[0].message_id);
    assert(messages[3].body_complete && messages[3].message_id == messages[2].message_id);
    npm::NpmHttp1Framer close(Config(1024));
    messages.clear();
    assert(close.Consume(npm::NpmTcpStreamOrigin::kSyn, "HTTP/1.0 200\r\n\r\nbody", 30, &messages) == Error::kNone);
    assert(messages.size() == 1 && messages[0].headers_complete && !messages[0].body_complete);
    assert(close.OnEnd(npm::NpmTcpStreamEndReason::kFin, &messages) == Error::kNone);
    assert(messages.size() == 2 && messages[1].body_complete && messages[1].message_id == messages[0].message_id);
}

void TestIncompleteEndAndControlLimit() {
    for (const char* input : {
             "GET / HTTP/1.1\r\nHost: incomplete",
             "POST / HTTP/1.1\r\nContent-Length: 4\r\n\r\nAB",
             "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nAB",
             "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nX: incomplete",
         }) {
        npm::NpmHttp1Framer framer(Config(1024));
        std::vector<npm::NpmHttp1FramedMessage> messages;
        assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, input, 1, &messages) == Error::kNone);
        assert(framer.OnEnd(npm::NpmTcpStreamEndReason::kFin, &messages) == Error::kIncomplete && framer.Disabled());
        for (const auto& message : messages) assert(!message.body_complete);
    }
    const std::string header = "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n";
    const size_t budget = header.size() + std::string("0\r\n").size() + 2;
    npm::NpmHttp1Framer framer(Config(static_cast<uint32_t>(budget)));
    std::vector<npm::NpmHttp1FramedMessage> messages;
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, header + "0\r\nX: a\r\n\r\n", 1, &messages) ==
           Error::kHeaderLimit);
    assert(messages.size() == 1 && messages[0].headers_complete && !messages[0].body_complete);
    assert(framer.Disabled());
    assert(framer.RetainedBytes() == 0);
}

void ExpectRejected(std::string_view input, Error expected, uint32_t limit = 65536) {
    npm::NpmHttp1Framer framer(Config(limit));
    std::vector<npm::NpmHttp1FramedMessage> messages;
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, input, 100, &messages) == expected);
    assert(framer.Disabled());
    for (const auto& message : messages) assert(!message.body_complete);
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, "GET / HTTP/1.1\r\n\r\n", 101, &messages) != Error::kNone);
    for (const auto& message : messages) assert(!message.body_complete);
}

void TestRejections() {
    ExpectRejected("GET / HTTP/1.1\n\n", Error::kMalformed);
    ExpectRejected("GET / HTTP/1.1\r\n X: y\r\n\r\n", Error::kMalformed);
    ExpectRejected("GET / HTTP/1.1\r\nX : y\r\n\r\n", Error::kMalformed);
    ExpectRejected("GET / HTTP/1.1\r\nX: \x01\r\n\r\n", Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx", Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nx", Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\nContent-Length: 1\r\n\r\n", Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n\r\n",
                   Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nTransfer-Encoding: gzip\r\n\r\n", Error::kUnsupported);
    ExpectRejected("GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nContent-Length: 18446744073709551616\r\n\r\n", Error::kMalformed);
    ExpectRejected("NOT HTTP\r\n\r\nGET / HTTP/1.1\r\n\r\n", Error::kMalformed);
    ExpectRejected("GET / HTTP/2\r\n\r\n", Error::kUnsupported);
    ExpectRejected(std::string("GET / HTTP/1.1\r\nX: ") + std::string(1024, 'a') + "\r\n\r\n", Error::kHeaderLimit,
                   1024);
    ExpectRejected("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\nX\r\n", Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n1\r\naX", Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n X: y\r\n\r\n", Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n1;=bad\r\na\r\n0\r\n\r\n", Error::kMalformed);
    ExpectRejected("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n1;foo=\"open\r\na\r\n0\r\n\r\n",
                   Error::kMalformed);
    ExpectRejected(
        std::string("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n") + std::string(1000, '0') + "\r\n\r\n",
        Error::kHeaderLimit, 1024);
    npm::NpmHttp1Framer midstream(Config(1024));
    std::vector<npm::NpmHttp1FramedMessage> messages;
    assert(midstream.Consume(npm::NpmTcpStreamOrigin::kMidstream, "GET / HTTP/1.1\r\n\r\n", 1, &messages) ==
           Error::kMidstream);
    assert(midstream.Disabled() && messages.empty());
    npm::NpmHttp1Framer gap(Config(1024));
    assert(gap.OnGap() == Error::kGap);
    assert(gap.Consume(npm::NpmTcpStreamOrigin::kSyn, "GET / HTTP/1.1\r\n\r\n", 1, &messages) != Error::kNone);
    assert(messages.empty());
}

class StreamingMatcher final : public flowsql::IFlowHttpRequestMatcher {
 public:
    void Reset() noexcept override {
        tail.clear();
        found = false;
        query_length = 0;
        path_length = 0;
    }
    void Append(flowsql::FlowHttpField field, std::string_view bytes) noexcept override {
        if (field != flowsql::FlowHttpField::kUriQuery) return;
        for (char c : bytes) {
            tail += c;
            if (tail.size() > 4) tail.erase(0, 1);
            if (tail == "tail") found = true;
        }
    }
    void End(flowsql::FlowHttpField field, uint64_t length) noexcept override {
        if (field == flowsql::FlowHttpField::kUriQuery) query_length = length;
        if (field == flowsql::FlowHttpField::kPath) path_length = length;
    }
    void Invalidate(flowsql::FlowHttpField) noexcept override { assert(false); }
    flowsql::FlowHttpLabelResult Finish() const noexcept override { return {found ? 42u : 0u, true}; }
    void Release() noexcept override {}
    std::string tail;
    bool found = false;
    uint64_t query_length = 0;
    uint64_t path_length = 0;
};

void TestStreamingMatch() {
    auto config = Config(65536);
    config.max_uri_bytes = 8;
    for (bool save : {false, true}) {
        config.save_uri_query = save;
        config.max_uri_query_bytes = 4;
        StreamingMatcher matcher;
        npm::NpmHttp1Framer framer(config, &matcher);
        std::vector<npm::NpmHttp1FramedMessage> messages;
        const std::string input = "GET http://a.test/long/path?" + std::string(20000, 'x') + "tail HTTP/1.1\r\n\r\n";
        for (size_t i = 0; i < input.size(); i += 3)
            assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, std::string_view(input).substr(i, 3), 1, &messages) ==
                   Error::kNone);
        assert(messages.size() == 2 && messages[0].head.request_label_id == 42);
        assert(!messages[0].head.uri && matcher.query_length == 20004 && matcher.path_length == 10);
        assert(messages[0].head.labeling_complete);
        if (!save) assert(!messages[0].head.uri_query);
    }
}

void TestDrainAndMetrics() {
    npm::NpmHttp1Framer framer(Config(65536));
    std::vector<npm::NpmHttp1FramedMessage> messages;
    std::string input;
    const std::string request = "GET / HTTP/1.1\r\n\r\n";
    for (int i = 0; i < 1000; ++i) input += request;
    size_t completed = 0;
    auto drain = [&] {
        assert(messages.size() <= 2);
        for (const auto& message : messages)
            if (message.body_complete) {
                assert(message.metrics.header_bytes == request.size());
                assert(message.metrics.body_bytes == 0 && message.metrics.message_bytes == request.size());
                assert(message.metrics.complete && message.metrics.end_at_ns == 3);
                ++completed;
            }
        messages.clear();
        return 0;
    };
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, input, 3, &messages, {}, drain) == Error::kNone);
    assert(completed == 1000 && messages.empty());
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, "POST / HTTP/1.1\r\nContent-Length: 2\r\n\r\n", 5,
                          &messages) == Error::kNone);
    assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, "ab", std::nullopt, &messages) == Error::kNone);
    assert(messages.size() == 2 && messages[1].metrics.complete);
    assert(!messages[1].metrics.times_known && !messages[1].metrics.end_at_ns);
    for (auto reason : {npm::NpmTcpStreamEndReason::kReset, npm::NpmTcpStreamEndReason::kSessionEnd}) {
        npm::NpmHttp1Framer closed(Config(1024));
        messages.clear();
        assert(closed.Consume(npm::NpmTcpStreamOrigin::kSyn, "HTTP/1.0 200\r\n\r\nabc", 7, &messages) == Error::kNone);
        assert(closed.OnEnd(reason, &messages) == Error::kIncomplete);
        assert(messages.size() == 1 && closed.Metrics().body_bytes == 3 && !closed.Metrics().complete);
    }
}

void TestMetadata() {
    using Field = npm::NpmHttp1Field;
    using Status = npm::NpmHttp1FieldStatus;
    for (bool save : {false, true}) {
        auto config = Config(65536);
        config.save_uri_query = save;
        config.max_uri_query_bytes = 7;
        config.max_field_bytes = 16;
        const std::string input = "GET /orders%3F?q=" + std::string(48000, 'x') +
                                  "?tail HTTP/1.1\r\nHost: API.Example:8080\r\nUser-Agent: " + std::string(1024, 'a') +
                                  "  \r\n\r\n";
        for (size_t chunk : {size_t{1}, size_t{31}, input.size()}) {
            npm::NpmHttp1Framer framer(config);
            std::vector<npm::NpmHttp1FramedMessage> messages;
            for (size_t pos = 0; pos < input.size(); pos += chunk) {
                assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, std::string_view(input).substr(pos, chunk), 1,
                                      &messages) == Error::kNone);
                assert(framer.RetainedBytes() < 200);
            }
            assert(messages.size() == 2);
            const auto& head = messages[0].head;
            assert(head.uri == "/orders%3F");
            assert(head.fields[static_cast<size_t>(Field::kUriQuery)].length == 48007);
            assert(head.fields[static_cast<size_t>(Field::kUriQuery)].status ==
                   (save ? Status::kTruncated : Status::kNotSaved));
            if (save)
                assert(head.uri_query == "q=xxxxx");
            else
                assert(!head.uri_query);
            assert(head.user_agent == std::string(16, 'a'));
            assert(head.fields[static_cast<size_t>(Field::kUserAgent)].length == 1024);
            assert(head.fields[static_cast<size_t>(Field::kUserAgent)].status == Status::kTruncated);
            assert(head.request_host == "api.example" && head.request_port == 8080);
        }
    }
    auto config = Config(65536);
    config.save_uri_query = true;
    config.extra_headers = true;
    for (const std::string target :
         {"/plain", "/empty?", "http://API.Example:80/a?x=1", "HTTP://API.Example:80/a?x=1", "*"}) {
        npm::NpmHttp1Framer framer(config);
        std::vector<npm::NpmHttp1FramedMessage> messages;
        const std::string input =
            "GET " + target + " HTTP/1.1\r\nHost: fallback\r\nReferer: /ref\r\nContent-Type: text/plain\r\n\r\n";
        for (char c : input)
            assert(framer.Consume(npm::NpmTcpStreamOrigin::kSyn, {&c, 1}, 1, &messages) == Error::kNone);
        assert(messages.size() == 2);
        const auto& head = messages[0].head;
        assert(head.uri == target.substr(0, target.find('?')));
        assert(head.referer == "/ref" && head.content_type == "text/plain");
        if (target == "/empty?") assert(head.uri_query == "");
        if (target == "/plain") assert(!head.uri_query);
        if (target.front() == 'h' || target.front() == 'H')
            assert(head.request_host == "api.example" && head.request_port == 80);
    }
    config.max_uri_bytes = 4;
    npm::NpmHttp1Framer limited(config);
    std::vector<npm::NpmHttp1FramedMessage> messages;
    assert(limited.Consume(npm::NpmTcpStreamOrigin::kSyn, "GET /longpath?ok HTTP/1.1\r\n\r\n", 1, &messages) ==
           Error::kNone);
    assert(!messages[0].head.uri && messages[0].head.uri_query == "ok");
    assert(messages[0].head.fields[static_cast<size_t>(Field::kUri)].status == Status::kTooLong);
}

}  // namespace

int main() {
    TestDrainAndMetrics();
    TestStreamingMatch();
    TestMetadata();
    TestBoundaries();
    TestStreamEvents();
    TestTimesAndOwnership();
    TestHeaderBeforeBody();
    TestIncompleteEndAndControlLimit();
    TestRejections();
}
