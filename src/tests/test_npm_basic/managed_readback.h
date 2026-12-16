// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/api.h>
#include <cassert>

namespace flowsql::test {
inline void AssertHistoryMetadata(const arrow::Schema& actual, const arrow::Schema& expected,
                                  const std::string& entity) {
    auto metadata = expected.metadata()->Copy();
    metadata->Append("flowsql.producer", "npm.basic");
    assert(metadata->Get("flowsql.entity").ValueOrDie() == entity);
    metadata->Append("flowsql.role", "history");
    metadata->Append("flowsql.dictionary_resource", "/resources/managed_dictionaries/" + entity + "_history");
    assert(actual.metadata() && actual.metadata()->Equals(*metadata));
}
}  // namespace flowsql::test
