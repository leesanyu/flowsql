// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/iaccess_tools.h>
namespace flowsql::artifacts {
// Input field mappings belong to a saved data evidence; no inferred data semantics.
void ValidateDisplay(const dataset::Value& block, const dataset::Value& evidence);
}  // namespace flowsql::artifacts
