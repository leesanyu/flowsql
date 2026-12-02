// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/iaccess_tools.h>
#include <functional>
namespace flowsql::workspace {
using ArtifactRead = std::function<dataset::Json(const std::string&, const dataset::Value&)>;
dataset::Json ComputeEvidence(const dataset::Value& input, const ArtifactRead& read);
dataset::Json BindSelection(const dataset::Value& input, const ArtifactRead& read);
}  // namespace flowsql::workspace
