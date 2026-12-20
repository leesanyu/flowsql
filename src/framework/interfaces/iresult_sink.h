// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <common/guid.h>
#include <common/typedef.h>
#include <cstdint>
#include <memory>
#include <string>
namespace arrow {
class Schema;
class RecordBatch;
}  // namespace arrow
namespace flowsql {
const Guid IID_RESULT_SINK_FACTORY = {0x86b65f11, 0x9acd, 0x42ae, {0x92, 0x81, 0x68, 0xc9, 0x57, 0x2a, 0x17, 0x51}};
struct ResultSinkContext {
    uint32_t contract_version = 1;
    std::string target, task_id;
};
struct ResultSinkReport {
    std::string publication_id, state, code, stage, binding_json;
    // A completed write partitions all input rows into these four mutually exclusive outcomes.
    uint64_t input_rows = 0, confirmed_rows = 0, rolled_back_rows = 0, not_sent_rows = 0, unknown_rows = 0;
    std::string detail;
};
// Open/Write/Finish are serialized by the caller. Cancel/Report may run concurrently.
interface IResultSinkWriter {
    virtual ~IResultSinkWriter() = default;
    virtual int Open(std::shared_ptr<arrow::Schema> schema) = 0;
    virtual int Write(const std::shared_ptr<arrow::RecordBatch>& batch) = 0;
    virtual int Finish() = 0;
    virtual void Cancel() = 0;
    virtual ResultSinkReport Report() const = 0;
};
interface IResultSinkFactory {
    virtual ~IResultSinkFactory() = default;
    virtual int CreateWriter(const ResultSinkContext&, std::unique_ptr<IResultSinkWriter>*) = 0;
};
}  // namespace flowsql
