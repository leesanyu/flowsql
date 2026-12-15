// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <common/guid.h>
#include <common/typedef.h>
#include <functional>

namespace flowsql {
const Guid IID_PLUGIN_READINESS = {0x9c4b7ae1, 0x7211, 0x4464, {0x88, 0x37, 0xaa, 0x60, 0xc3, 0x0b, 0x12, 0x68}};
interface IPluginReadiness {
    // A background pass can run only between successful StartAll and the first Stop.
    virtual void WhileReady(const std::function<void()>& pass) = 0;
};
}  // namespace flowsql
