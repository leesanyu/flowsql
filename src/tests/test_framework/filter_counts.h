// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#pragma once

#include <string>
#include <vector>

// 仅由过滤测试目标注入。计数位置在真实调用入口和向 Arrow 交付批次处。
namespace flowsql::testing {
struct FilterCounts {
    int parses = 0;
    int bindings = 0;
    int evaluations = 0;
    int extracts = 0;
    int appends = 0;
    std::vector<std::vector<std::string>> copied_columns;
};
inline FilterCounts filter_counts;
}  // namespace flowsql::testing
