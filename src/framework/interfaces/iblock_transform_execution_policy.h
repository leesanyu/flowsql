// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <common/guid.h>
#include <common/typedef.h>
#include <memory>
#include <string>
namespace arrow {
class Schema;
}
namespace flowsql {
const Guid IID_BLOCK_TRANSFORM_EXECUTION_POLICY_PROVIDER = {
    0xe81a9fa4, 0xf063, 0x4a61, {0x92, 0x47, 0x03, 0x85, 0xa1, 0x59, 0x67, 0x3f}};
struct BlockTransformExecutionRequest {
    const char* with_params_json;
    const char* exact_source;
    bool continuous_input = false;
    bool managed_output = false;
};
struct BlockTransformExecutionPolicy {
    bool requires_async = false;
    bool continuous = false;
    bool requires_managed = false;
    // Only a selected foreground entity grants projection/filter privileges on a managed output.
    std::shared_ptr<arrow::Schema> foreground_schema;
    bool allow_projection = false;
    bool allow_filter = false;
    std::string error;
};
interface IBlockTransformExecutionPolicyProvider {
    virtual ~IBlockTransformExecutionPolicyProvider() = default;
    // Resolve configuration only. Do not create a task, read input or open a writer.
    virtual int DescribeExecution(const BlockTransformExecutionRequest& request, BlockTransformExecutionPolicy* output)
        const = 0;
};
}  // namespace flowsql
