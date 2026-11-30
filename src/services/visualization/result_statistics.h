// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/iaccess_tools.h>
#include <chrono>

namespace flowsql::visualization {
// Trusted, complete F1 typed result. Request schema is validated at the gateway.
// Preserves basis/source and adds calculation input digest, algorithm and parameters.
// No source IO or browser statistics; throws AccessError for unsupported inputs/budgets.
dataset::Json CalculateResult(const dataset::Value& input, const dataset::Value& calculation,
                              const std::chrono::steady_clock::time_point& deadline);
}  // namespace flowsql::visualization
