// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/status.h>
#include <framework/interfaces/idatabase_channel.h>

#include <memory>
#include <vector>

namespace arrow {
class DataType;
}

namespace flowsql {

// A sparse list of computed columns, in zero-based result coordinates. Names come from the cursor.
struct DatabaseResultColumn {
    int index;
    std::shared_ptr<arrow::DataType> type;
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
