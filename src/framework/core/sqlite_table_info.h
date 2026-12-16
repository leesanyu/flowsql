// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#pragma once

#include <arrow/type.h>
#include <framework/interfaces/idatabase_result_binding.h>

namespace flowsql {

// PRAGMA table_info returns cid, name, type, notnull, dflt_value and pk, even for an empty table.
inline std::vector<DatabaseResultColumn> SqliteTableInfoColumns() {
    return {{0, arrow::int64(), false}, {1, arrow::utf8(), false}, {2, arrow::utf8(), false},
            {3, arrow::int64(), false}, {4, arrow::utf8(), true},  {5, arrow::int64(), false}};
}

}  // namespace flowsql
