// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/idatabase_published_source.h>

namespace flowsql::npm {
std::shared_ptr<IPublishedDatasetAdapter> BindNpmPublication(const PublishedSource& source,
                                                             const std::string& contract);
}  // namespace flowsql::npm
