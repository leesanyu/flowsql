// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/api.h>
#include <common/typedef.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace flowsql {
struct AnalysisDataset {
    std::string dataset_id;
    std::shared_ptr<arrow::Table> table;
};
struct AnalysisOutput {
    AnalysisOutput() = default;
    AnalysisOutput(const AnalysisOutput&) = default;
    AnalysisOutput(AnalysisOutput&&) noexcept = default;
    AnalysisOutput& operator=(AnalysisOutput other) noexcept {
        lifetime.swap(other.lifetime);
        auxiliary.swap(other.auxiliary);
        basis_json.swap(other.basis_json);
        views_json.swap(other.views_json);
        return *this;
    }
    // Tables, their Schema and derived objects must be destroyed before this library owner.
    std::shared_ptr<void> lifetime;
    std::vector<AnalysisDataset> auxiliary;
    std::string basis_json = "{}";
    std::string views_json = "[]";
};
// Capability of one execution instance. Collect exactly once, after successful Work, before releasing that instance.
interface IOperatorAnalysisOutput {
    virtual ~IOperatorAnalysisOutput() = default;
    virtual int CollectAnalysisOutput(AnalysisOutput * output, std::string * error) = 0;
};
}  // namespace flowsql
