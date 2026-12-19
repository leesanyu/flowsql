// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef _FLOWSQL_SERVICES_DATABASE_DATABASE_CHANNEL_H_
#define _FLOWSQL_SERVICES_DATABASE_DATABASE_CHANNEL_H_

#include <framework/interfaces/idatabase_arrow_write.h>
#include <framework/interfaces/idatabase_atomic_target.h>
#include <framework/interfaces/idatabase_channel.h>
#include <framework/interfaces/idatabase_exploration.h>
#include <framework/interfaces/idatabase_published_source.h>
#include <framework/interfaces/idatabase_snapshot_source.h>
#include <framework/interfaces/idatabase_transfer.h>
#include <framework/interfaces/imanaged_dataset.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include "db_session.h"
#include "idb_driver.h"

namespace flowsql {
namespace database {

// DatabaseChannel — 通用数据库通道实现
// 持有 IDbDriver 弱引用和 Session 工厂，支持连接池复用
class DatabaseChannel : public IDatabaseChannel,
                        public IDatabaseTransfer,
                        public IDatabasePreparedCommand,
                        public IDatabaseArrowWrite,
                        public IDatabaseSnapshotSource,
                        public IDatabasePublishedSource,
                        public IManagedDatasetRegistry,
                        public IDatabaseAtomicTarget,
                        public IDatabaseExplorationSource {
 public:
    using SessionFactory = std::function<std::shared_ptr<IDbSession>()>;

    DatabaseChannel(const std::string& type, const std::string& name,
                    IDbDriver* driver,  // 弱引用，不持有所有权
                    SessionFactory session_factory, std::unordered_map<std::string, std::string> parameters);
    std::unique_ptr<ITransferInsert> OpenTransferInsert() override;
    arrow::Result<TransferRelation> InspectTransfer(const std::string& table) override;
    arrow::Status ReadTransfer(const std::string& sql, const TransferLimits& limits, const TransferConsumer& consumer,
                               TransferReadStats* stats) override;
    ~DatabaseChannel() override;

    // IChannel
    const char* Category() override { return type_.c_str(); }
    const char* Name() override { return name_.c_str(); }
    const char* Type() override { return ChannelType::kDatabase; }
    const char* Schema() override { return "[]"; }  // TODO: 查询数据库元数据

    int Open() override;
    int Close() override;
    bool IsOpened() const override { return opened_; }
    int Flush() override { return 0; }

    // IDatabaseChannel（使用 Session 创建 Reader/Writer）
    int CreateReader(const char* query, IBatchReader** reader) override;
    int CreateWriter(const char* table, IBatchWriter** writer) override;
    bool IsConnected() override;
    const char* GetLastError() override { return last_error_.c_str(); }

    // IDatabaseChannel 列式接口
    int CreateArrowReader(const char* query, IArrowReader** reader) override;
    int CreateArrowWriter(const char* table, IArrowWriter** writer) override;
    int ExecuteQueryArrow(const char* query, std::vector<std::shared_ptr<arrow::RecordBatch>>* batches) override;
    int WriteArrowBatches(const char* table, const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches) override;
    int WriteArrowBatchesWithPool(const char* table, const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches,
                                  arrow::MemoryPool* pool) override;

    // IDatabaseChannel 通用接口
    int ExecuteSql(const char* sql) override;
    int ExecutePrepared(const char* sql, const DatabaseParameter* parameters, size_t parameter_count) override;
    int ExecutePreparedBatch(const char* sql, const DatabaseParameter* parameters, size_t parameters_per_execution,
                             size_t execution_count) override;

    int CreateSnapshotSession(const DatabaseSnapshotOptions& options,
                              std::shared_ptr<IDatabaseSnapshotSession>* output) override;
    int CreateExplorationSession(const DatabaseSnapshotOptions& options,
                                 std::shared_ptr<IDatabaseExplorationSession>* output) override;
    int DeclareManaged(const std::string& producer, const std::vector<std::string>& relations,
                       DataSemanticsError* error) override;
    int CreatePublishedProgressReader(const DatabaseSnapshotOptions& options,
                                      std::shared_ptr<IDatabasePublishedProgressReader>* output) override;

    DatabaseAtomicStatus AcquireAtomicSession(const DatabaseAtomicSessionOptions& options,
                                              std::shared_ptr<IDatabaseAtomicSession>* output) override;

 private:
    std::string type_;
    std::string name_;
    IDbDriver* driver_;  // 弱引用
    SessionFactory session_factory_;
    std::unordered_map<std::string, std::string> parameters_;
    bool opened_ = false;
    std::string last_error_;
};

}  // namespace database
}  // namespace flowsql

#endif  // _FLOWSQL_SERVICES_DATABASE_DATABASE_CHANNEL_H_
