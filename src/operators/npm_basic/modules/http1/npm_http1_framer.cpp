// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "npm_http1_framer.h"

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

namespace flowsql::npm {
namespace {

using Error = NpmHttp1FramerError;

bool TokenByte(unsigned char c) {
    if (c >= '0' && c <= '9') return true;
    if (c >= 'A' && c <= 'Z') return true;
    if (c >= 'a' && c <= 'z') return true;
    return std::string_view("!#$%&'*+-.^_`|~").find(static_cast<char>(c)) != std::string_view::npos;
}

bool Printable(unsigned char c) { return c >= 0x20 && c <= 0x7e; }

std::string_view TrimOws(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
    return value;
}

bool ParseDecimal(std::string_view text, uint64_t* value) {
    if (text.empty()) return false;
    uint64_t number = 0;
    for (unsigned char digit : text) {
        if (digit < '0' || digit > '9') return false;
        const uint64_t next = digit - '0';
        if (number > (std::numeric_limits<uint64_t>::max() - next) / 10) return false;
        number = number * 10 + next;
    }
    *value = number;
    return true;
}

bool ParseHex(std::string_view text, uint64_t* value) {
    if (text.empty()) return false;
    uint64_t number = 0;
    for (unsigned char c : text) {
        uint8_t digit;
        if (c >= '0' && c <= '9')
            digit = c - '0';
        else if (c >= 'a' && c <= 'f')
            digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            digit = c - 'A' + 10;
        else
            return false;
        if (number > (std::numeric_limits<uint64_t>::max() - digit) / 16) return false;
        number = number * 16 + digit;
    }
    *value = number;
    return true;
}

bool ParseChunkLine(std::string_view line, uint64_t* length) {
    const size_t separator = line.find(';');
    if (!ParseHex(line.substr(0, separator), length)) return false;
    size_t cursor = separator;
    while (cursor != std::string_view::npos && cursor < line.size()) {
        if (line[cursor++] != ';') return false;
        const size_t name_begin = cursor;
        while (cursor < line.size() && TokenByte(static_cast<unsigned char>(line[cursor]))) ++cursor;
        if (cursor == name_begin) return false;
        if (cursor < line.size() && line[cursor] == '=') {
            ++cursor;
            if (cursor < line.size() && line[cursor] == '"') {
                ++cursor;
                bool closed = false;
                while (cursor < line.size()) {
                    const unsigned char byte = static_cast<unsigned char>(line[cursor++]);
                    if (byte == '"') {
                        closed = true;
                        break;
                    }
                    if (byte == '\\') {
                        if (cursor == line.size() || !Printable(static_cast<unsigned char>(line[cursor++])))
                            return false;
                    } else if (byte != '\t' && !Printable(byte)) {
                        return false;
                    }
                }
                if (!closed) return false;
            } else {
                const size_t value_begin = cursor;
                while (cursor < line.size() && TokenByte(static_cast<unsigned char>(line[cursor]))) ++cursor;
                if (cursor == value_begin) return false;
            }
        }
        if (cursor == line.size()) break;
        if (line[cursor] != ';') return false;
    }
    return true;
}

Error ParseField(std::string_view line, std::string_view* name, std::string_view* value) {
    if (line.empty() || line.front() == ' ' || line.front() == '\t') return Error::kMalformed;
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos || colon == 0) return Error::kMalformed;
    *name = line.substr(0, colon);
    for (unsigned char c : *name) {
        if (!TokenByte(c)) return Error::kMalformed;
    }
    *value = line.substr(colon + 1);
    for (unsigned char c : *value) {
        if (c != '\t' && !Printable(c)) return Error::kMalformed;
    }
    *value = TrimOws(*value);
    return Error::kNone;
}

using Field = NpmHttp1Field;
using Status = NpmHttp1FieldStatus;
constexpr size_t Index(Field field) { return static_cast<size_t>(field); }
FlowHttpField MatchField(Field field) {
    switch (field) {
        case Field::kUri:
            return FlowHttpField::kUri;
        case Field::kUriQuery:
            return FlowHttpField::kUriQuery;
        case Field::kRequestHost:
            return FlowHttpField::kHost;
        case Field::kUserAgent:
            return FlowHttpField::kUserAgent;
        case Field::kReferer:
            return FlowHttpField::kReferer;
        case Field::kContentType:
            return FlowHttpField::kContentType;
        case Field::kContentEncoding:
            return FlowHttpField::kContentEncoding;
        default:
            return FlowHttpField::kCount;
    }
}
}  // namespace

NpmHttp1Framer::NpmHttp1Framer(const NpmHttp1Config& config, IFlowHttpRequestMatcher* matcher)
    : max_header_bytes_(config.max_header_bytes),
      max_uri_bytes_(config.max_uri_bytes),
      max_uri_query_bytes_(config.max_uri_query_bytes),
      max_field_bytes_(config.max_field_bytes),
      save_uri_query_(config.save_uri_query),
      extra_headers_(config.extra_headers),
      matcher_(matcher) {}

size_t NpmHttp1Framer::RetainedBytes() const noexcept {
    size_t bytes = line_.size() + scratch_.size() + target_prefix_.size() + target_authority_.size();
    for (auto member : kNpmHttp1TextMembers)
        if (current_.*member) bytes += (current_.*member)->size();
    if (current_.method) bytes += current_.method->size();
    return bytes;
}

NpmHttp1FramerError NpmHttp1Framer::Fail(Error error) noexcept {
    stage_ = Stage::kDisabled;
    line_.clear();
    scratch_.clear();
    target_prefix_.clear();
    target_authority_.clear();
    current_ = {};
    return error;
}

void NpmHttp1Framer::Observe(size_t count, bool header, bool body, std::optional<int64_t> time) {
    metrics_.message_bytes += count;
    if (header) metrics_.header_bytes += count;
    if (body) metrics_.body_bytes += count;
    if (!time)
        metrics_.times_known = false;
    else {
        if (!metrics_.start_at_ns || *time < *metrics_.start_at_ns) metrics_.start_at_ns = time;
        if (!metrics_.last_at_ns || *time > *metrics_.last_at_ns) metrics_.last_at_ns = time;
    }
}

void NpmHttp1Framer::AppendText(Field field, std::string_view bytes) {
    auto& info = current_.fields[Index(field)];
    auto& text = current_.*kNpmHttp1TextMembers[Index(field)];
    info.length += bytes.size();
    if (info.status == Status::kAmbiguous) return;
    const bool save = field == Field::kUriQuery ? save_uri_query_
                      : (field == Field::kReferer || field == Field::kContentType || field == Field::kContentEncoding ||
                         field == Field::kServer)
                          ? extra_headers_
                          : true;
    const size_t limit = field == Field::kUri        ? max_uri_bytes_
                         : field == Field::kUriQuery ? max_uri_query_bytes_
                                                     : max_field_bytes_;
    if (save) {
        if (!text) text.emplace();
        text->append(bytes.substr(0, std::min(bytes.size(), limit - text->size())));
        info.status = Status::kIncomplete;
    } else
        info.status = Status::kNotSaved;
    const auto match = MatchField(field);
    if (matcher_ && !current_.is_response && match != FlowHttpField::kCount) matcher_->Append(match, bytes);
}

void NpmHttp1Framer::FinishText(Field field, uint64_t trailing) {
    auto& info = current_.fields[Index(field)];
    if (info.status == Status::kAmbiguous) return;
    info.length -= trailing;
    auto& text = current_.*kNpmHttp1TextMembers[Index(field)];
    if (text) {
        if (text->size() > info.length) text->resize(static_cast<size_t>(info.length));
        info.status = text->size() == info.length ? Status::kComplete : Status::kTruncated;
    }
    const auto match = MatchField(field);
    if (matcher_ && !current_.is_response && match != FlowHttpField::kCount) matcher_->End(match, info.length);
}

void NpmHttp1Framer::AppendUri(std::string_view bytes) {
    const uint64_t begin = current_.fields[Index(Field::kUri)].length;
    AppendText(Field::kUri, bytes);
    if (target_prefix_.size() < 8) {
        for (char c : bytes.substr(0, 8 - target_prefix_.size()))
            target_prefix_ += c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    }
    if (!path_begin_) {
        if (target_prefix_.front() == '/')
            path_begin_ = 0;
        else {
            size_t scheme = target_prefix_.compare(0, 7, "http://") == 0 ? 7 : target_prefix_ == "https://" ? 8 : 0;
            if (scheme) {
                const size_t skip = begin < scheme ? static_cast<size_t>(scheme - begin) : 0;
                const size_t slash = bytes.find('/', skip);
                if (slash != std::string_view::npos) path_begin_ = begin + slash;
            }
        }
    }
    const size_t scheme = target_prefix_.compare(0, 7, "http://") == 0 ? 7 : target_prefix_ == "https://" ? 8 : 0;
    if (current_.method == "CONNECT" || scheme) {
        const uint64_t authority_begin = current_.method == "CONNECT" ? 0 : scheme;
        const uint64_t authority_end = path_begin_.value_or(begin + bytes.size());
        const uint64_t from = std::max(begin, authority_begin);
        const uint64_t to = std::min(begin + bytes.size(), authority_end);
        if (to > from) {
            const auto part = bytes.substr(static_cast<size_t>(from - begin), static_cast<size_t>(to - from));
            authority_length_ += part.size();
            target_authority_.append(part.substr(0, max_field_bytes_ + 8 - target_authority_.size()));
        }
    }
    if (matcher_ && path_begin_ && begin + bytes.size() > *path_begin_) {
        const size_t skip = begin < *path_begin_ ? static_cast<size_t>(*path_begin_ - begin) : 0;
        matcher_->Append(FlowHttpField::kPath, bytes.substr(skip));
    }
}

void NpmHttp1Framer::ResolveAuthority(std::string_view value, const char* source) {
    auto& info = current_.fields[Index(Field::kRequestHost)];
    current_.authority_source = source;
    info.length = value.size();
    info.status = Status::kInvalid;
    if (value.empty()) return;
    std::string_view host = value;
    std::string_view port;
    if (value.front() == '[') {
        const size_t end = value.find(']');
        if (end == std::string_view::npos || end == 1) return;
        host = value.substr(0, end + 1);
        if (end + 1 < value.size()) {
            if (value[end + 1] != ':') return;
            port = value.substr(end + 2);
            if (port.empty()) return;
        }
    } else {
        const size_t colon = value.find(':');
        if (colon != std::string_view::npos) {
            host = value.substr(0, colon);
            port = value.substr(colon + 1);
            if (port.empty()) return;
        }
    }
    if (host.empty()) return;
    for (unsigned char c : host)
        if (c <= 32 || c >= 127 || c == '@' || c == '/' || c == '?' || c == '#') return;
    std::optional<uint16_t> parsed_port;
    if (!port.empty()) {
        uint64_t number;
        if (!ParseDecimal(port, &number) || number > 65535) return;
        parsed_port = static_cast<uint16_t>(number);
    }
    info.length = host.size();
    if (host.size() > max_field_bytes_) {
        info.status = Status::kTooLong;
        return;
    }
    current_.request_host = std::string(host);
    for (char& c : *current_.request_host)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    current_.request_port = parsed_port;
    info.status = Status::kComplete;
}

NpmHttp1FramerError NpmHttp1Framer::FinishTarget() {
    const uint64_t size = current_.fields[Index(Field::kUri)].length;
    if (!size) return Fail(Error::kMalformed);
    FinishText(Field::kUri);
    if (query_seen_) FinishText(Field::kUriQuery);
    const std::string_view uri = *current_.uri;
    if (current_.method == "CONNECT") {
        current_.target_form = "authority";
        if (target_authority_.size() == authority_length_)
            ResolveAuthority(target_authority_, "request_target");
        else
            current_.fields[Index(Field::kRequestHost)].status = Status::kTooLong;
    } else if (uri.front() == '/')
        current_.target_form = "origin";
    else if (uri == "*" && size == 1)
        current_.target_form = "asterisk";
    else {
        size_t scheme = target_prefix_.rfind("http://", 0) == 0 ? 7 : target_prefix_ == "https://" ? 8 : 0;
        if (!scheme) return Fail(Error::kUnsupported);
        current_.target_form = "absolute";
        if (target_authority_.size() == authority_length_)
            ResolveAuthority(target_authority_, "request_target");
        else
            current_.fields[Index(Field::kRequestHost)].status = Status::kTooLong;
        if (!path_begin_ && matcher_) {
            matcher_->Append(FlowHttpField::kPath, "/");
            matcher_->End(FlowHttpField::kPath, 1);
        }
    }
    if (matcher_ && path_begin_) matcher_->End(FlowHttpField::kPath, size - *path_begin_);
    if (uri.size() != size) {
        current_.uri.reset();
        current_.fields[Index(Field::kUri)].status = Status::kTooLong;
    }
    return Error::kNone;
}

NpmHttp1FramerError NpmHttp1Framer::StartField() {
    header_kind_ = HeaderKind::kIgnored;
    value_started_ = false;
    value_length_ = trailing_ows_ = 0;
    if (long_name_) {
        scratch_.clear();
        return Error::kNone;
    }
    const std::string_view name = scratch_;
    if (name == "content-length") {
        if (content_length_seen_) return Fail(Error::kMalformed);
        content_length_seen_ = true;
        header_kind_ = HeaderKind::kContentLength;
    } else if (name == "transfer-encoding") {
        if (transfer_encoding_seen_) return Fail(Error::kMalformed);
        transfer_encoding_seen_ = true;
        header_kind_ = HeaderKind::kTransferEncoding;
    } else {
        std::optional<Field> field;
        if (name == "host")
            field = Field::kHost;
        else if (name == "user-agent" && !current_.is_response)
            field = Field::kUserAgent;
        else if (name == "referer" && !current_.is_response)
            field = Field::kReferer;
        else if (name == "content-type")
            field = Field::kContentType;
        else if (name == "content-encoding")
            field = Field::kContentEncoding;
        else if (name == "server" && current_.is_response)
            field = Field::kServer;
        if (field) {
            header_kind_ = HeaderKind::kText;
            header_field_ = *field;
            const uint32_t bit = 1u << Index(*field);
            if (seen_fields_ & bit) {
                if (*field == Field::kHost) return Fail(Error::kMalformed);
                current_.*kNpmHttp1TextMembers[Index(*field)] = std::nullopt;
                current_.fields[Index(*field)].status = Status::kAmbiguous;
                if (matcher_ && !current_.is_response && MatchField(*field) != FlowHttpField::kCount)
                    matcher_->Invalidate(MatchField(*field));
            }
            seen_fields_ |= bit;
            AppendText(*field, {});
        }
    }
    scratch_.clear();
    return Error::kNone;
}

NpmHttp1FramerError NpmHttp1Framer::FinishField() {
    if (header_kind_ == HeaderKind::kText)
        FinishText(header_field_, trailing_ows_);
    else if (header_kind_ == HeaderKind::kContentLength) {
        if (value_length_ == trailing_ows_) return Fail(Error::kMalformed);
        current_.content_length = content_length_;
    } else if (header_kind_ == HeaderKind::kTransferEncoding) {
        if (value_length_ - trailing_ows_ != 7) transfer_encoding_supported_ = false;
    }
    return Error::kNone;
}

NpmHttp1FramerError NpmHttp1Framer::ConsumeHeader(std::string_view bytes, size_t* index, std::optional<int64_t> time,
                                                  const std::function<NpmHttp1ResponseContext()>& response_context,
                                                  std::vector<NpmHttp1FramedMessage>* messages) {
    if (control_bytes_seen_ >= max_header_bytes_) return Fail(Error::kHeaderLimit);
    if (current_message_id_ == 0) {
        if (next_message_id_ == 0) return Fail(Error::kUnsupported);
        current_message_id_ = next_message_id_++;
    }
    const size_t available = std::min<size_t>(bytes.size() - *index, max_header_bytes_ - control_bytes_seen_);
    const auto rest = bytes.substr(*index, available);
    const char first = rest.front();
    size_t count = 1;
    if (header_stage_ == HeaderStage::kTarget || header_stage_ == HeaderStage::kValue) {
        const auto end = rest.find_first_of(header_stage_ == HeaderStage::kTarget ? " \r\n" : "\r\n");
        if (end != 0) {
            count = end == std::string_view::npos ? rest.size() : end;
            auto span = rest.substr(0, count);
            for (unsigned char c : span)
                if ((header_stage_ == HeaderStage::kTarget ? c < 0x21 || c > 0x7e : c != '\t' && !Printable(c)))
                    return Fail(Error::kMalformed);
            Observe(count, true, false, time);
            *index += count;
            control_bytes_seen_ += count;
            if (header_stage_ == HeaderStage::kTarget) {
                if (!query_seen_) {
                    const size_t query = span.find('?');
                    if (query == std::string_view::npos)
                        AppendUri(span);
                    else {
                        if (query) AppendUri(span.substr(0, query));
                        query_seen_ = true;
                        AppendText(Field::kUriQuery, span.substr(query + 1));
                    }
                } else
                    AppendText(Field::kUriQuery, span);
            } else {
                if (!value_started_) {
                    const size_t nonspace = span.find_first_not_of(" \t");
                    if (nonspace == std::string_view::npos) return Error::kNone;
                    span.remove_prefix(nonspace);
                    value_started_ = true;
                }
                if (header_kind_ == HeaderKind::kText) AppendText(header_field_, span);
                if (header_kind_ == HeaderKind::kContentLength || header_kind_ == HeaderKind::kTransferEncoding) {
                    for (char c : span) {
                        if (c == ' ' || c == '\t')
                            ++trailing_ows_;
                        else {
                            if (header_kind_ == HeaderKind::kContentLength) {
                                if (trailing_ows_ || c < '0' || c > '9' ||
                                    content_length_ > (std::numeric_limits<uint64_t>::max() - (c - '0')) / 10)
                                    return Fail(Error::kMalformed);
                                content_length_ = content_length_ * 10 + (c - '0');
                            } else if (trailing_ows_ || value_length_ >= 7 ||
                                       (c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c) != "chunked"[value_length_])
                                transfer_encoding_supported_ = false;
                            trailing_ows_ = 0;
                        }
                        ++value_length_;
                    }
                } else {
                    const size_t last = span.find_last_not_of(" \t");
                    trailing_ows_ =
                        last == std::string_view::npos ? trailing_ows_ + span.size() : span.size() - last - 1;
                }
            }
            return Error::kNone;
        }
    }
    Observe(1, true, false, time);
    ++*index;
    ++control_bytes_seen_;
    switch (header_stage_) {
        case HeaderStage::kWord:
            if (first == ' ') {
                if (scratch_.empty()) return Fail(Error::kMalformed);
                if (scratch_.rfind("HTTP/", 0) == 0) {
                    current_.is_response = true;
                    if (scratch_ == "HTTP/1.0")
                        current_.version = NpmHttp1Version::k10;
                    else if (scratch_ != "HTTP/1.1")
                        return Fail(Error::kUnsupported);
                    header_stage_ = HeaderStage::kStatus;
                } else {
                    for (unsigned char c : scratch_)
                        if (!TokenByte(c)) return Fail(Error::kMalformed);
                    current_.method = scratch_;
                    current_.labeling_enabled = matcher_ != nullptr;
                    if (!save_uri_query_) current_.fields[Index(Field::kUriQuery)].status = Status::kNotSaved;
                    header_stage_ = HeaderStage::kTarget;
                    if (matcher_) {
                        matcher_->Reset();
                        matcher_->Append(FlowHttpField::kMethod, scratch_);
                        matcher_->End(FlowHttpField::kMethod, scratch_.size());
                    }
                }
                scratch_.clear();
            } else {
                if (!Printable(first) || scratch_.size() >= 1024) return Fail(Error::kMalformed);
                scratch_ += first;
            }
            break;
        case HeaderStage::kTarget:
            if (first != ' ') return Fail(Error::kMalformed);
            if (auto error = FinishTarget(); error != Error::kNone) return error;
            header_stage_ = HeaderStage::kVersion;
            break;
        case HeaderStage::kVersion:
            if (first == '\r') {
                if (scratch_ == "HTTP/1.0")
                    current_.version = NpmHttp1Version::k10;
                else if (scratch_ != "HTTP/1.1")
                    return Fail(Error::kUnsupported);
                scratch_.clear();
                header_stage_ = HeaderStage::kLf;
            } else {
                if (!Printable(first)) return Fail(Error::kMalformed);
                if (scratch_.size() >= 8) return Fail(Error::kUnsupported);
                scratch_ += first;
            }
            break;
        case HeaderStage::kStatus:
            if (first == '\r') {
                uint64_t code;
                if (scratch_.size() < 3 || !ParseDecimal(std::string_view(scratch_).substr(0, 3), &code) ||
                    code < 100 || code > 599)
                    return Fail(Error::kMalformed);
                current_.status_code = static_cast<uint16_t>(code);
                scratch_.clear();
                header_stage_ = HeaderStage::kLf;
            } else {
                if (!Printable(first) || (scratch_.size() == 3 && first != ' ')) return Fail(Error::kMalformed);
                if (scratch_.size() < 4) scratch_ += first;
            }
            break;
        case HeaderStage::kName:
            if (first == '\r' && scratch_.empty() && !long_name_)
                header_stage_ = HeaderStage::kEndLf;
            else if (first == ':' && (!scratch_.empty() || long_name_)) {
                if (auto error = StartField(); error != Error::kNone) return error;
                header_stage_ = HeaderStage::kValue;
            } else {
                if (!TokenByte(first)) return Fail(Error::kMalformed);
                if (scratch_.size() < 64)
                    scratch_ += first >= 'A' && first <= 'Z' ? first + 'a' - 'A' : first;
                else
                    long_name_ = true;
            }
            break;
        case HeaderStage::kValue:
            if (first != '\r') return Fail(Error::kMalformed);
            if (auto error = FinishField(); error != Error::kNone) return error;
            header_stage_ = HeaderStage::kLf;
            break;
        case HeaderStage::kLf:
            if (first != '\n') return Fail(Error::kMalformed);
            header_stage_ = HeaderStage::kName;
            long_name_ = false;
            break;
        case HeaderStage::kEndLf:
            if (first != '\n') return Fail(Error::kMalformed);
            return ParseHeaders(response_context, messages);
    }
    return Error::kNone;
}

NpmHttp1FramerError NpmHttp1Framer::ParseHeaders(const std::function<NpmHttp1ResponseContext()>& response_context,
                                                 std::vector<NpmHttp1FramedMessage>* messages) {
    if (content_length_seen_ && transfer_encoding_seen_) return Fail(Error::kMalformed);
    if (transfer_encoding_seen_ && !transfer_encoding_supported_) return Fail(Error::kUnsupported);
    if (!current_.is_response) {
        if (current_.target_form == "origin" || current_.target_form == "asterisk") {
            const auto& raw = current_.fields[Index(Field::kHost)];
            if (raw.status == Status::kComplete)
                ResolveAuthority(*current_.host, "host_header");
            else if (raw.status != Status::kAbsent)
                current_.fields[Index(Field::kRequestHost)].status = Status::kTooLong;
        }
        if (matcher_) {
            const auto status = current_.fields[Index(Field::kRequestHost)].status;
            if (status == Status::kComplete) {
                matcher_->Append(FlowHttpField::kHost, *current_.request_host);
                matcher_->End(FlowHttpField::kHost, current_.request_host->size());
            } else if (status != Status::kAbsent)
                matcher_->Invalidate(FlowHttpField::kHost);
            const auto result = matcher_->Finish();
            current_.labeling_complete = result.complete;
            if (result.complete) current_.request_label_id = result.label_id;
        }
    }
    current_.complete_at_ns = metrics_.times_known ? metrics_.last_at_ns : std::nullopt;
    current_.metrics = metrics_;
    const auto request = current_.is_response && response_context ? response_context() : NpmHttp1ResponseContext{};
    const auto status = current_.status_code.value_or(0);
    const bool connect = request.request_is_connect && status >= 200 && status < 300;
    stop_after_current_ = current_.is_response && (status == 101 || connect);
    const bool no_body = current_.is_response && (request.request_is_head || connect || status < 200 || status == 204 ||
                                                  status == 205 || status == 304);
    current_.framing = no_body                   ? NpmHttp1Framing::kNoBody
                       : transfer_encoding_seen_ ? NpmHttp1Framing::kChunked
                       : content_length_seen_    ? NpmHttp1Framing::kContentLength
                       : current_.is_response    ? NpmHttp1Framing::kCloseDelimited
                                                 : NpmHttp1Framing::kNoBody;
    const auto framing = current_.framing;
    messages->push_back({current_message_id_, std::move(current_), true, false, metrics_});
    current_ = {};
    if (framing == NpmHttp1Framing::kNoBody || (framing == NpmHttp1Framing::kContentLength && content_length_ == 0))
        return FinishMessage(messages);
    if (framing == NpmHttp1Framing::kContentLength) {
        remaining_ = content_length_;
        stage_ = Stage::kFixedBody;
    } else if (framing == NpmHttp1Framing::kChunked)
        stage_ = Stage::kChunkLine;
    else
        stage_ = Stage::kCloseBody;
    return Error::kNone;
}

void NpmHttp1Framer::ResetHeader() {
    current_ = {};
    scratch_.clear();
    target_prefix_.clear();
    path_begin_.reset();
    target_authority_.clear();
    authority_length_ = 0;
    header_stage_ = HeaderStage::kWord;
    control_bytes_seen_ = seen_fields_ = 0;
    long_name_ = query_seen_ = content_length_seen_ = transfer_encoding_seen_ = false;
    transfer_encoding_supported_ = true;
    content_length_ = 0;
    metrics_ = {};
}

NpmHttp1FramerError NpmHttp1Framer::FinishMessage(std::vector<NpmHttp1FramedMessage>* messages) {
    metrics_.complete = true;
    if (metrics_.times_known) metrics_.end_at_ns = metrics_.last_at_ns;
    messages->push_back({current_message_id_, {}, false, true, metrics_});
    current_message_id_ = 0;
    stage_ = stop_after_current_ ? Stage::kTunnel : Stage::kHeaders;
    stop_after_current_ = false;
    ResetHeader();
    return Error::kNone;
}

NpmHttp1FramerError NpmHttp1Framer::AppendControlByte(char byte, std::string* target) {
    if (control_bytes_seen_ >= max_header_bytes_) return Fail(Error::kHeaderLimit);
    ++control_bytes_seen_;
    target->push_back(byte);
    const size_t size = target->size();
    if (byte == '\n' && (size < 2 || (*target)[size - 2] != '\r')) return Fail(Error::kMalformed);
    if (size >= 2 && (*target)[size - 2] == '\r' && byte != '\n') return Fail(Error::kMalformed);
    return Error::kNone;
}

NpmHttp1FramerError NpmHttp1Framer::Consume(NpmTcpStreamOrigin origin, std::string_view bytes,
                                            std::optional<int64_t> captured_at_ns,
                                            std::vector<NpmHttp1FramedMessage>* messages,
                                            const std::function<NpmHttp1ResponseContext()>& response_context,
                                            const std::function<int()>& drain) {
    if (!messages) return Error::kInvalidOutput;
    if (stage_ == Stage::kDisabled) return Error::kIncomplete;
    if (!started_) {
        if (origin != NpmTcpStreamOrigin::kSyn) return Fail(Error::kMidstream);
        started_ = true;
    }
    try {
        size_t index = 0;
        while (index < bytes.size()) {
            if (stage_ == Stage::kTunnel) return Error::kNone;
            if (stage_ == Stage::kHeaders) {
                const auto error = ConsumeHeader(bytes, &index, captured_at_ns, response_context, messages);
                if (error != Error::kNone) return error;
                if (drain && !messages->empty() && drain()) return Error::kConsumerFailed;
                continue;
            }
            if (stage_ == Stage::kCloseBody) {
                Observe(bytes.size() - index, false, true, captured_at_ns);
                return Error::kNone;
            }
            if (stage_ == Stage::kFixedBody || stage_ == Stage::kChunkBody) {
                const size_t count = static_cast<size_t>(std::min<uint64_t>(remaining_, bytes.size() - index));
                Observe(count, false, true, captured_at_ns);
                index += count;
                remaining_ -= count;
                if (remaining_ == 0) {
                    if (stage_ == Stage::kFixedBody) {
                        FinishMessage(messages);
                        if (drain && drain()) return Error::kConsumerFailed;
                    } else
                        stage_ = Stage::kChunkCr;
                }
                continue;
            }
            const char byte = bytes[index++];
            Observe(1, false, false, captured_at_ns);
            if (stage_ == Stage::kChunkCr) {
                if (byte != '\r') return Fail(Error::kMalformed);
                stage_ = Stage::kChunkLf;
                continue;
            }
            if (stage_ == Stage::kChunkLf) {
                if (byte != '\n') return Fail(Error::kMalformed);
                stage_ = Stage::kChunkLine;
                continue;
            }
            const auto error = AppendControlByte(byte, &line_);
            if (error != Error::kNone) return error;
            if (line_.size() >= 2 && line_.compare(line_.size() - 2, 2, "\r\n") == 0) {
                const std::string_view content(line_.data(), line_.size() - 2);
                if (stage_ == Stage::kChunkLine) {
                    uint64_t length;
                    if (!ParseChunkLine(content, &length)) return Fail(Error::kMalformed);
                    stage_ = length == 0 ? Stage::kTrailers : Stage::kChunkBody;
                    remaining_ = length;
                } else {
                    if (content.empty()) {
                        line_.clear();
                        FinishMessage(messages);
                        if (drain && drain()) return Error::kConsumerFailed;
                        continue;
                    }
                    std::string_view name, value;
                    if (ParseField(content, &name, &value) != Error::kNone) return Fail(Error::kMalformed);
                }
                line_.clear();
            }
        }
        return Error::kNone;
    } catch (const std::bad_alloc&) {
        return Fail(Error::kAllocationFailed);
    }
}

NpmHttp1FramerError NpmHttp1Framer::Consume(const NpmTcpStreamEvent& event, NpmTcpStreamOrigin origin,
                                            std::vector<NpmHttp1FramedMessage>* messages,
                                            const std::function<NpmHttp1ResponseContext()>& response_context,
                                            const std::function<int()>& drain) {
    if (event.kind == NpmTcpStreamEventKind::kGap) return OnGap();
    if (event.kind == NpmTcpStreamEventKind::kEnd) {
        const auto error = OnEnd(*event.end_reason, messages);
        if (drain && !messages->empty() && drain()) return Error::kConsumerFailed;
        return error;
    }
    if (event.kind != NpmTcpStreamEventKind::kData || !event.bytes.data || event.bytes.size == 0)
        return Fail(Error::kMalformed);
    return Consume(origin, {reinterpret_cast<const char*>(event.bytes.data), event.bytes.size}, event.captured_at_ns,
                   messages, response_context, drain);
}
NpmHttp1FramerError NpmHttp1Framer::OnGap() noexcept { return Fail(Error::kGap); }
NpmHttp1FramerError NpmHttp1Framer::OnEnd(NpmTcpStreamEndReason reason,
                                          std::vector<NpmHttp1FramedMessage>* messages) noexcept {
    if (stage_ == Stage::kDisabled) return Error::kNone;
    if (!messages) return Error::kInvalidOutput;
    if (stage_ == Stage::kCloseBody && reason == NpmTcpStreamEndReason::kFin) {
        try {
            FinishMessage(messages);
        } catch (const std::bad_alloc&) {
            return Fail(Error::kAllocationFailed);
        }
        stage_ = Stage::kDisabled;
        return Error::kNone;
    }
    if (stage_ == Stage::kTunnel || (stage_ == Stage::kHeaders && metrics_.message_bytes == 0)) {
        stage_ = Stage::kDisabled;
        return Error::kNone;
    }
    return Fail(Error::kIncomplete);
}

}  // namespace flowsql::npm
