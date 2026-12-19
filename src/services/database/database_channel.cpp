// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "database_channel.h"
#include "atomic_target.h"
#include "managed_dataset.h"
#include "published_source.h"

#include "arrow_adapters.h"
#include "capability_interfaces.h"
#include "snapshot_read.h"

#include <common/log.h>
#include <cstdio>

namespace flowsql {
namespace database {

DatabaseChannel::DatabaseChannel(const std::string& type, const std::string& name, IDbDriver* driver,
                                 SessionFactory session_factory,
                                 std::unordered_map<std::string, std::string> parameters)
    : type_(type),
      name_(name),
      driver_(driver),
      session_factory_(std::move(session_factory)),
      parameters_(std::move(parameters)) {}

DatabaseChannel::~DatabaseChannel() {
    if (opened_) Close();
}

int DatabaseChannel::CreateExplorationSession(const DatabaseSnapshotOptions& options,
                                              std::shared_ptr<IDatabaseExplorationSession>* output) {
    output->reset();
    if ((type_ != "sqlite" && type_ != "mysql" && type_ != "postgres" && type_ != "clickhouse") || !opened_ ||
        !session_factory_ || options.struct_size != sizeof(options) || options.contract_version != 1 ||
        !options.operation_timeout_ms)
        return -1;
    auto session = session_factory_();
    auto query = std::dynamic_pointer_cast<IDatabaseExplorationSession>(session);
    auto* snapshot = dynamic_cast<IDbSnapshotSession*>(session.get());
    auto read_options = options;
    if (type_ == "clickhouse") read_options.consistent_transaction = false;
    if (!query || !snapshot || snapshot->BeginSnapshot(read_options) != 0) return -1;
    *output = std::move(query);
    return 0;
}

int DatabaseChannel::Open() {
    if (opened_) return 0;
    // 驱动已由 DatabasePlugin 负责连接，这里只验证连接状态
    if (!driver_ || !driver_->IsConnected()) return -1;
    opened_ = true;
    return 0;
}

int DatabaseChannel::Close() {
    if (!opened_) return 0;
    // 只标记关闭，不调用 Disconnect()，驱动由 DatabasePlugin 统一管理生命周期
    opened_ = false;
    return 0;
}

int DatabaseChannel::CreateReader(const char* query, IBatchReader** reader) {
    last_error_.clear();
    if (!opened_) {
        last_error_ = std::string("channel not opened (") + type_ + "." + name_ + ")";
        return -1;
    }
    if (!session_factory_) {
        last_error_ = std::string("session factory not set (") + type_ + "." + name_ + ")";
        return -1;
    }

    auto session = session_factory_();
    if (!session) {
        last_error_ = std::string("failed to create session (") + type_ + "." + name_ + ")";
        return -1;
    }

    auto* batch_readable = dynamic_cast<IBatchReadable*>(session.get());
    if (!batch_readable) {
        last_error_ = std::string("session does not support batch reading (") + type_ + "." + name_ + ")";
        return -1;
    }

    LOG_INFO("DatabaseChannel::CreateReader: executing query on %s.%s: %s", type_.c_str(), name_.c_str(), query);
    int ret = batch_readable->CreateReader(query, reader);
    if (ret != 0) {
        // session 是局部变量，必须在销毁前拷贝错误
        last_error_ = batch_readable->GetLastError();
    }
    return ret;
}

int DatabaseChannel::CreateWriter(const char* table, IBatchWriter** writer) {
    last_error_.clear();
    if (!opened_ || !session_factory_) {
        last_error_ = "channel not opened";
        return -1;
    }

    auto session = session_factory_();
    if (!session) {
        last_error_ = "failed to create session";
        return -1;
    }

    auto* batch_writable = dynamic_cast<IBatchWritable*>(session.get());
    if (!batch_writable) {
        last_error_ = std::string("session does not support batch writing (") + type_ + "." + name_ + ")";
        return -1;
    }

    int ret = batch_writable->CreateWriter(table, writer);
    if (ret != 0) last_error_ = batch_writable->GetLastError();
    return ret;
}

bool DatabaseChannel::IsConnected() {
    if (!driver_) return false;
    return driver_->IsConnected();
}

namespace {
class SnapshotLease final : public IDatabaseSnapshotSession {
 public:
    explicit SnapshotLease(std::shared_ptr<IDbSession> session)
        : session_(std::move(session)), reader_(dynamic_cast<IDbSnapshotSession*>(session_.get())) {}
    int ReadPage(const char* sql, const DatabaseParameter* parameters, size_t count,
                 std::shared_ptr<arrow::Schema> expected, uint32_t rows, uint64_t bytes,
                 std::shared_ptr<arrow::RecordBatch>* output) override {
        if (!output) return -1;
        output->reset();
        if (!sql || std::string_view(sql).substr(0, 7) != "SELECT " || !expected || rows > 65536 || bytes == 0 ||
            bytes > 1024ULL * 1024 * 1024 || (count && !parameters))
            return -1;
        return reader_->SnapshotPage(sql, parameters, count, std::move(expected), rows, bytes, output);
    }
    void Cancel() override { reader_->CancelSnapshot(); }
    std::string LastError() const override { return session_->GetLastError(); }

 private:
    std::shared_ptr<IDbSession> session_;
    IDbSnapshotSession* reader_;
};
}  // namespace
int DatabaseChannel::CreateSnapshotSession(const DatabaseSnapshotOptions& options,
                                           std::shared_ptr<IDatabaseSnapshotSession>* output) {
    if (!output) return -1;
    output->reset();
    if (!opened_ || !session_factory_ || options.struct_size != sizeof(options) || options.contract_version != 1 ||
        !options.operation_timeout_ms || options.operation_timeout_ms > 3600000)
        return -1;
    auto session = session_factory_();
    auto* reader = session ? dynamic_cast<IDbSnapshotSession*>(session.get()) : nullptr;
    if (!reader || reader->BeginSnapshot(options) != 0) {
        last_error_ = session ? session->GetLastError() : "snapshot session unavailable";
        return -1;
    }
    *output = std::make_shared<SnapshotLease>(std::move(session));
    return 0;
}

int DatabaseChannel::DeclareManaged(const std::string& producer, const std::vector<std::string>& relations,
                                    DataSemanticsError* error) {
    auto session = session_factory_();
    if (!session) {
        *error = {"SOURCE_UNAVAILABLE", "cannot open managed registration session", ""};
        return -1;
    }
    return session->managed_source->Declare(*session, producer, relations, error);
}

int DatabaseChannel::CreatePublishedProgressReader(const DatabaseSnapshotOptions& options,
                                                   std::shared_ptr<IDatabasePublishedProgressReader>* output) {
    if (!output) return -1;
    output->reset();
    if (!opened_ || options.struct_size != sizeof(options) || options.contract_version != 1 ||
        !options.operation_timeout_ms || options.operation_timeout_ms > 3600000)
        return -1;
    auto session = session_factory_();
    if (!session || !session->managed_source || !session->managed_source->plugins) return -1;
    *output = MakePublishedReader(this, session->managed_source, options);
    return 0;
}

DatabaseAtomicStatus DatabaseChannel::AcquireAtomicSession(const DatabaseAtomicSessionOptions& options,
                                                           std::shared_ptr<IDatabaseAtomicSession>* output) {
    if (output) output->reset();
    auto* provider = dynamic_cast<AtomicTargetConfiguration*>(driver_);
    if (!opened_ || !provider) return {DatabaseAtomicCode::kUnsupported, "atomic target unavailable"};
    return MakeAtomicSession(type_, provider->atomic_parameters, options, output);
}

// ==================== 列式数据库接口实现 ====================

int DatabaseChannel::CreateArrowReader(const char* query, IArrowReader** reader) {
    if (!opened_ || !session_factory_) {
        *reader = nullptr;
        return -1;
    }
    auto session = session_factory_();
    if (!session) {
        *reader = nullptr;
        return -1;
    }
    // dynamic_cast 检查 IArrowReadable 能力接口（仅列式数据库 Session 实现此接口）
    auto* arrow_readable = dynamic_cast<IArrowReadable*>(session.get());
    if (!arrow_readable) {
        *reader = nullptr;
        return -1;
    }
    *reader = new ArrowReaderAdapter(std::move(session), query);
    return 0;
}

int DatabaseChannel::CreateArrowWriter(const char* table, IArrowWriter** writer) {
    if (!opened_ || !session_factory_) {
        *writer = nullptr;
        return -1;
    }
    auto session = session_factory_();
    if (!session) {
        *writer = nullptr;
        return -1;
    }
    // dynamic_cast 检查 IArrowWritable 能力接口（仅列式数据库 Session 实现此接口）
    auto* arrow_writable = dynamic_cast<IArrowWritable*>(session.get());
    if (!arrow_writable) {
        *writer = nullptr;
        return -1;
    }
    *writer = new ArrowWriterAdapter(std::move(session), table);
    return 0;
}

int DatabaseChannel::ExecuteQueryArrow(const char* query, std::vector<std::shared_ptr<arrow::RecordBatch>>* batches) {
    last_error_.clear();
    if (!opened_ || !session_factory_) {
        last_error_ = "channel not opened or session factory not set";
        return -1;
    }
    auto session = session_factory_();
    if (!session) {
        last_error_ = "failed to create session";
        return -1;
    }
    int ret = session->ExecuteQueryArrow(query, batches);
    if (ret != 0) last_error_ = session->GetLastError();
    return ret;
}

int DatabaseChannel::WriteArrowBatches(const char* table,
                                       const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches) {
    last_error_.clear();
    if (!opened_ || !session_factory_) {
        last_error_ = "channel not opened or session factory not set";
        return -1;
    }
    auto session = session_factory_();
    if (!session) {
        last_error_ = "failed to create session";
        return -1;
    }
    int ret = session->WriteArrowBatches(table, batches);
    if (ret != 0) last_error_ = session->GetLastError();
    return ret;
}

int DatabaseChannel::WriteArrowBatchesWithPool(const char* table,
                                               const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches,
                                               arrow::MemoryPool* pool) {
    last_error_.clear();
    if (!opened_ || !session_factory_) {
        last_error_ = "channel not opened or session factory not set";
        return -1;
    }
    auto session = session_factory_();
    auto* writer = session ? dynamic_cast<IDatabaseArrowWrite*>(session.get()) : nullptr;
    if (!writer) {
        last_error_ = "session has no budgeted Arrow write capability";
        return -1;
    }
    const int result = writer->WriteArrowBatchesWithPool(table, batches, pool);
    if (result != 0) last_error_ = session->GetLastError();
    return result;
}

int DatabaseChannel::ExecuteSql(const char* sql) {
    last_error_.clear();
    if (!opened_ || !session_factory_) {
        last_error_ = "channel not opened or session factory not set";
        return -1;
    }
    auto session = session_factory_();
    if (!session) {
        last_error_ = "failed to create session";
        return -1;
    }
    int ret = session->ExecuteSql(sql);
    if (ret < 0) last_error_ = session->GetLastError();
    return ret;
}

int DatabaseChannel::ExecutePrepared(const char* sql, const DatabaseParameter* parameters, size_t parameter_count) {
    last_error_.clear();
    if (!opened_ || !session_factory_) {
        last_error_ = "channel not opened or session factory not set";
        return -1;
    }
    auto session = session_factory_();
    if (!session) {
        last_error_ = "failed to create session";
        return -1;
    }
    const int ret = session->ExecutePrepared(sql, parameters, parameter_count);
    if (ret < 0) last_error_ = session->GetLastError();
    return ret;
}

int DatabaseChannel::ExecutePreparedBatch(const char* sql, const DatabaseParameter* parameters,
                                          size_t parameters_per_execution, size_t execution_count) {
    last_error_.clear();
    if (!opened_ || !session_factory_) {
        last_error_ = "channel not opened or session factory not set";
        return -1;
    }
    auto session = session_factory_();
    if (!session) {
        last_error_ = "failed to create session";
        return -1;
    }
    const int ret = session->ExecutePreparedBatch(sql, parameters, parameters_per_execution, execution_count);
    if (ret < 0) last_error_ = session->GetLastError();
    return ret;
}

}  // namespace database
}  // namespace flowsql
