// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/status.h>
#include <framework/interfaces/idatabase_channel.h>

#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace arrow {
class DataType;
}

namespace flowsql {

// SUM, MIN and MAX may have a dynamic result type. Consult the input declaration only
// when the cursor has no non-null value from which to determine the actual type.
struct DatabaseAggregateInput {
    std::string table;
    std::string field;
    bool sum;
};

// A sparse list of computed columns. Use a zero-based index from the start, or a negative
// offset from the end after wildcard expansion (-1 is the last field). Names come from the cursor.
struct DatabaseResultColumn {
    int index;
    std::variant<std::shared_ptr<arrow::DataType>, DatabaseAggregateInput> type;
    bool nullable;
};

// Bind on the reader before the first GetSchema. Failure details are reported by IBatchReader.
interface IDatabaseResultBinding {
    virtual ~IDatabaseResultBinding() = default;
    virtual int BindResultColumns(const std::vector<DatabaseResultColumn>& columns) = 0;
};

inline arrow::Status BindResultColumns(IBatchReader* reader, const std::vector<DatabaseResultColumn>& columns) {
    if (columns.empty()) return arrow::Status::OK();
    auto* binding = dynamic_cast<IDatabaseResultBinding*>(reader);
    if (!binding) return arrow::Status::NotImplemented("reader cannot bind computed result columns");
    if (binding->BindResultColumns(columns)) return arrow::Status::Invalid(reader->GetLastError());
    return arrow::Status::OK();
}

}  // namespace flowsql
