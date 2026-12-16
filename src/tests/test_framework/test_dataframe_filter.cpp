// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <framework/core/dataframe.h>
#include <framework/core/filter_executor.h>
#include <framework/core/sql_aggregation.h>
#include <framework/core/sql_parser.h>

#include <cassert>
#include <optional>

#include "filter_counts.h"

using namespace flowsql;
using flowsql::testing::filter_counts;

namespace {
using Batch = std::shared_ptr<arrow::RecordBatch>;

Batch Sample(const std::vector<std::optional<int32_t>>& values) {
    arrow::Int32Builder numbers;
    arrow::StringBuilder names;
    for (auto v : values) {
        assert((v ? numbers.Append(*v) : numbers.AppendNull()).ok());
        assert(names.Append(v ? (*v == 2 ? "A AND B" : std::to_string(*v)) : "unknown").ok());
    }
    auto metadata = arrow::key_value_metadata({"description"}, {"名称"});
    arrow::FieldVector fields{arrow::field("value", arrow::int32()),
                              arrow::field("name", arrow::utf8(), false, metadata)};
    arrow::ArrayVector arrays{numbers.Finish().ValueOrDie(), names.Finish().ValueOrDie()};
    for (int i = 2; i < 16; ++i) {
        fields.push_back(arrow::field("other" + std::to_string(i), arrow::int32()));
        arrays.push_back(arrays.front());
    }
    return arrow::RecordBatch::Make(arrow::schema(fields, metadata), values.size(), arrays);
}

void CheckExecution() {
    DataFrame calibration;
    calibration.SetSchema({{"value", DataType::INT32}});
    assert(calibration.AppendRow({1}) == 0 && calibration.GetRow(0).size() == 1);
    assert(filter_counts.extracts == 1 && filter_counts.appends == 1);

    const auto input = Sample({1, 2, 3, std::nullopt});
    filter_counts = {};
    const auto plan = DataFrameFilter::Bind(input->schema(), "value >= 2").ValueOrDie();
    arrow::RecordBatchVector batches;
    for (int offset : {0, 2}) {
        batches.push_back(plan.Apply(input->Slice(offset, 2)).ValueOrDie());
        assert(filter_counts.evaluations == static_cast<int>(batches.size()));
        assert(batches.back()->num_rows() == 1 && batches.back()->num_columns() == 16);
    }
    assert(filter_counts.parses == 1 && filter_counts.bindings == 1);
    assert(filter_counts.extracts == 0 && filter_counts.appends == 0);
    assert(filter_counts.copied_columns.size() == 2);
    for (const auto& names : filter_counts.copied_columns) assert(names == input->schema()->field_names());
    const auto single = plan.Apply(input).ValueOrDie();
    assert(single->Equals(*arrow::ConcatenateRecordBatches(batches).ValueOrDie(), true));
    assert(single->Equals(*input->Slice(1, 2), true));

    filter_counts = {};
    const auto narrow = DataFrameFilter::Bind(input->schema(), "value >= 2", {"name"}).ValueOrDie();
    auto selected = narrow.Apply(input).ValueOrDie();
    assert(filter_counts.evaluations == 1 && filter_counts.copied_columns.size() == 1);
    assert(filter_counts.copied_columns.front() == std::vector<std::string>{"name"});
    assert(selected->Equals(**single->SelectColumns({1}), true));
    assert(selected->schema()->metadata()->Equals(*input->schema()->metadata()));
    assert(!DataFrameFilter::Bind(input->schema(), "value >= 2", {"absent"}).ok());
    assert(input->num_columns() == 16 && input->num_rows() == 4 && input->column(0)->IsNull(3));
}

void CheckAggregateMask() {
    const auto input = Sample({3, std::nullopt, 1, 2});
    for (const std::string condition : {"value >= 2 AND value < 3", "name = 'A AND B'", "NOT (value IN (1, 3))",
                                        "(value BETWEEN 2 AND 3 AND NOT (value IN (1, 2))) OR value IS NULL"}) {
        const auto stmt = SqlParser().Parse("SELECT COUNT(*) FROM dataframe.source WHERE " + condition);
        AggregatePlan aggregate;
        std::string error;
        assert(stmt.aggregation && BindAggregation(stmt.aggregation, input->schema(), &aggregate, &error));
        std::shared_ptr<arrow::BooleanArray> mask;
        assert(EvaluateFilterMask(input, aggregate.filter, &mask, &error) == FilterEvalError::kNone);
        DataFrame frame;
        frame.FromArrow(input);
        filter_counts = {};
        assert(frame.Filter(condition.c_str()) == 0);
        assert(filter_counts.extracts == 0 && filter_counts.appends == 0);
        const auto result = frame.ToArrow();
        int64_t kept = 0;
        for (int64_t i = 0; i < input->num_rows(); ++i) {
            if (mask->IsNull(i) || !mask->Value(i)) continue;
            assert(result->Slice(kept++, 1)->Equals(*input->Slice(i, 1), true));
        }
        assert(kept == result->num_rows());
        if (condition.find("IS NULL") != std::string::npos)
            assert(kept == 2 && result->column(0)->IsNull(1));
        else
            assert(kept == 1 && result->Equals(*input->Slice(3, 1), true));
    }
}
}  // namespace

int main() {
    CheckExecution();
    CheckAggregateMask();
}
