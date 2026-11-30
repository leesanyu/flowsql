// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <common/guid.h>
#include <common/channel_dataset.hpp>

namespace flowsql {
const Guid IID_ACCESS_GATEWAY = {0xf962a724, 0x383e, 0x408d, {0xa0, 0x87, 0x2e, 0x36, 0x52, 0xc2, 0x2f, 0x1e}};
const Guid IID_ACCESS_TOOL_MODULE = {0x180d02d6, 0xd16a, 0x43c8, {0x94, 0x58, 0x2f, 0x22, 0x3c, 0x81, 0x17, 0x99}};

struct __attribute__((visibility("default"))) AccessError : std::runtime_error {
    std::string code;
    int status;
    AccessError(std::string code, std::string message, int status = 400)
        : std::runtime_error(std::move(message)), code(std::move(code)), status(status) {}
};

const Guid IID_ACCESS_WEB_MODULE = {0xd23458ae, 0x7396, 0x46b3, {0xaf, 0xba, 0x90, 0x89, 0x5b, 0x74, 0xb0, 0x1c}};
// Public, immutable application code only. Paths are a fixed allowlist; object
// data and images must use authenticated tools. False means no matching asset.
interface IAccessWebModule {
    virtual ~IAccessWebModule() = default;
    virtual bool Asset(const std::string& path, std::string* mime, std::string* body) const = 0;
};

// Only trusted in-process plugins may supply principal. HTTP/MCP identity is
// established by the gateway credential, never by arguments or forwarded headers.
// Invoke validates the current F1 tool schema and grants; it cannot invoke modules.
// Calls may run concurrently; the host drains external entries before unloading.
interface IAccessGateway {
    virtual ~IAccessGateway() = default;
    virtual dataset::Json Invoke(const std::string& principal, const std::string& tool,
                                 const dataset::Value& arguments) = 0;
};

// Discovered by IID after all Load callbacks. Tools returns an array of MCP tool
// specifications permitted to this principal; absence means denial. Names must
// be unique across installed modules and F1. Invoke is called only after ingress
// schema validation, and also enforces independent module/object ownership.
// No network listener, credential database or source access is supplied by modules.
interface IAccessToolModule {
    virtual ~IAccessToolModule() = default;
    virtual dataset::Json Tools(const std::string& principal) const = 0;
    virtual dataset::Json Invoke(const std::string& principal, const std::string& tool,
                                 const dataset::Value& arguments) = 0;
};
}  // namespace flowsql
