// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/idatabase_published_source.h>

namespace flowsql::database {
struct ManagedSource;
std::shared_ptr<IDatabasePublishedProgressReader> MakePublishedReader(IDatabaseSnapshotSource* channel,
                                                                      std::shared_ptr<const ManagedSource> source,
                                                                      DatabaseSnapshotOptions options);
}  // namespace flowsql::database
