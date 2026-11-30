// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/iaccess_tools.h>
#include <atomic>
namespace flowsql::artifacts {
struct RendererBudget {
    uint64_t timeout_ms;
    uint64_t output_bytes;
    unsigned heap_mb;
    const std::atomic<bool>* cancel;
};
// Runs only the installed renderer with verified saved content on stdin. No shell,
// inherited credentials, client code, filesystem paths or network URLs are accepted.
// One bounded child per call; caller serializes renders. Throws on timeout/overflow.
dataset::Json RunArtifactRenderer(const std::string& script, const dataset::Value& content,
                                  const RendererBudget& budget);
}  // namespace flowsql::artifacts
