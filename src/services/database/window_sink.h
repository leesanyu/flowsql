// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/idatabase_atomic_target.h>
#include <framework/interfaces/idatabase_transfer.h>
#include <framework/interfaces/istream_window.h>
#include <optional>

namespace flowsql::database {
// A window is appended only to an existing, losslessly compatible table.
struct WindowTable {
    std::string dialect, channel, table;
    static std::optional<WindowTable> Parse(const std::string& target);
    arrow::Result<std::string> Bind(const arrow::Schema& schema, const TransferRelation& relation) const;
};

std::unique_ptr<IResultSinkWriter> MakeWindowWriter(WindowTable table, std::shared_ptr<IDatabaseChannel> lease,
                                                    std::shared_ptr<IDatabaseAtomicSession> session);
}  // namespace flowsql::database
