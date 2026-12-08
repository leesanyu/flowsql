// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef FLOWSQL_FRAMEWORK_IFLOW_HTTP_REQUEST_H_
#define FLOWSQL_FRAMEWORK_IFLOW_HTTP_REQUEST_H_

#include <common/typedef.h>

#include <cstdint>
#include <string_view>

namespace flowsql {

enum class FlowHttpField : uint8_t {
    kMethod,
    kUri,
    kUriQuery,
    kHost,
    kUserAgent,
    kReferer,
    kContentType,
    kContentEncoding,
    kPath,
    kCount
};

struct FlowHttpLabelResult {
    uint32_t label_id = 0;
    bool complete = true;
};

/** Task-private streaming state. Input is call-borrowed; Release precedes the owning label matcher. */
interface IFlowHttpRequestMatcher {
    virtual ~IFlowHttpRequestMatcher() = default;
    virtual void Reset() noexcept = 0;
    virtual void Append(FlowHttpField field, std::string_view bytes) noexcept = 0;
    /** End marks presence even for an empty value. Length excludes trailing OWS for header values. */
    virtual void End(FlowHttpField field, uint64_t length) noexcept = 0;
    virtual void Invalidate(FlowHttpField field) noexcept = 0;
    /** Called only after the complete request header has passed framing validation. */
    virtual FlowHttpLabelResult Finish() const noexcept = 0;
    virtual void Release() noexcept = 0;
};

}  // namespace flowsql
#endif
