// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef _FLOWSQL_FRAMEWORK_CORE_FILTER_EXECUTOR_H_
#define _FLOWSQL_FRAMEWORK_CORE_FILTER_EXECUTOR_H_

#include <arrow/api.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "filter_binding.h"

namespace flowsql {

enum class FilterEvalError : int32_t {
    kNone = 0,
    kInvalidArgument,
    kInvalidBoundExpression,
    kSchemaMismatch,
    kArrowError,
    kUnsupportedFunction,
};

// 一次普通 DataFrame 查询绑定一次，后续批次必须使用相同的输入结构。
class DataFrameFilter {
 public:
    // columns 为空时保留整行。谓词始终绑定到完整输入，投影只影响掩码的应用范围。
    static arrow::Result<DataFrameFilter> Bind(const std::shared_ptr<arrow::Schema>& schema,
                                               const std::string& condition,
                                               const std::vector<std::string>& columns = {});
    arrow::Result<std::shared_ptr<arrow::RecordBatch>> Apply(const std::shared_ptr<arrow::RecordBatch>& batch) const;

 private:
    DataFrameFilter() = default;
    std::shared_ptr<arrow::Schema> schema_;
    std::shared_ptr<const BoundFilterExpr> predicate_;
    std::vector<int> projection_;
};

/** Evaluate a bound predicate into one nullable boolean value per input row. */
FilterEvalError EvaluateFilterMask(
    const std::shared_ptr<arrow::RecordBatch>& batch,
    const std::shared_ptr<const BoundFilterExpr>& expression,
    std::shared_ptr<arrow::BooleanArray>* output,
    std::string* error);

/** Keep only rows whose evaluated predicate is true; false and null are dropped. */
FilterEvalError FilterRecordBatch(
    const std::shared_ptr<arrow::RecordBatch>& batch,
    const std::shared_ptr<const BoundFilterExpr>& expression,
    std::shared_ptr<arrow::RecordBatch>* output,
    std::string* error);

}  // namespace flowsql

#endif  // _FLOWSQL_FRAMEWORK_CORE_FILTER_EXECUTOR_H_
