// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef _FLOWSQL_SERVICES_DATABASE_DRIVERS_CLICKHOUSE_DRIVER_H_
#define _FLOWSQL_SERVICES_DATABASE_DRIVERS_CLICKHOUSE_DRIVER_H_

#include <framework/interfaces/idatabase_exploration.h>
#include <framework/interfaces/idatabase_transfer.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "../capability_interfaces.h"
#include "../db_session.h"
#include "../idb_driver.h"
#include "../snapshot_read.h"

namespace httplib {
class Client;
}

namespace flowsql {
namespace database {

struct ClickHouseWriteTransport;

// ClickHouseDriver — ClickHouse 数据库驱动
// 基于 HTTP 接口（8123 端口），使用 cpp-httplib，零新依赖
// 每次创建独立 Session；列式写入共享驱动的单个同步 keep-alive 连接。
class __attribute__((visibility("default"))) ClickHouseDriver : public IDbDriver, public IDbSessionFactoryProvider {
 public:
    ClickHouseDriver() = default;
    ~ClickHouseDriver() override = default;

    // IDbDriver 实现
    int Connect(const std::unordered_map<std::string, std::string>& params) override;
    int Disconnect() override {
        connected_ = false;
        write_transport_.reset();
        return 0;
    }
    bool IsConnected() override { return connected_; }
    const char* DriverName() override { return "clickhouse"; }
    const char* LastError() override { return last_error_.c_str(); }
    bool Ping() override;

    // 创建 Session（每次返回新实例，HTTP 无状态）
    std::shared_ptr<IDbSession> CreateSession() override;

 private:
    std::string host_;
    int port_ = 8123;
    std::string user_;
    std::string password_;
    std::string database_;
    bool connected_ = false;
    int64_t metadata_deadline_ = 0;
    std::string last_error_;
    std::shared_ptr<ClickHouseWriteTransport> write_transport_;
};

// ClickHouseSession — ClickHouse 会话实现
// 直接继承 IDbSession，覆盖 Arrow 方法
// 同时继承 IArrowReadable + IArrowWritable，供 DatabaseChannel::CreateArrowReader/Writer 的 dynamic_cast 检查
// 不继承 RelationDbSessionBase（ClickHouse 是列式数据库，不走行式路径）
class ClickHouseSession : public IDbSession,
                          public IArrowReadable,
                          public IArrowWritable,
                          public IDbSnapshotSession,
                          public ITransferInsert,
                          public IDatabaseExplorationSession {
 public:
    ClickHouseSession(const std::string& host, int port, const std::string& user, const std::string& password,
                      const std::string& database, std::shared_ptr<ClickHouseWriteTransport> write_transport = nullptr);
    ~ClickHouseSession() override = default;

    void CancelInsert() override;
    bool InsertSent() const override { return insert_sent_; }
    int BeginSnapshot(const DatabaseSnapshotOptions& options) override;
    int SnapshotPage(const char* sql, const DatabaseParameter* parameters, size_t count,
                     std::shared_ptr<arrow::Schema> expected, uint32_t rows, uint64_t bytes,
                     std::shared_ptr<arrow::RecordBatch>* output) override;
    void CancelSnapshot() override;
    int Query(const char* sql, const DatabaseParameter* parameters, size_t count, uint32_t rows, uint64_t bytes,
              ExplorationResult* output) override;
    void Cancel() override;
    std::string QueryError() const override { return last_error_; }
    // ==================== 列式接口（核心实现）====================

    // 执行 Arrow 查询：构造 "{sql} FORMAT ArrowStream"，POST，解析响应体
    int ExecuteQueryArrow(const char* sql, std::vector<std::shared_ptr<arrow::RecordBatch>>* batches) override;

    // 写入 Arrow batches：序列化为 Arrow IPC Stream，POST INSERT
    int WriteArrowBatches(const char* table, const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches) override;
    int WriteArrowBatchesWithPool(const char* table, const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches,
                                  arrow::MemoryPool* pool) override;

    // ==================== 行式接口（DDL 等）====================

    // 执行 SQL（DDL/DML），走普通 HTTP 文本响应
    int ExecuteSql(const char* sql) override;
    int ExecutePrepared(const char* sql, const DatabaseParameter* parameters, size_t parameter_count) override;
    int ExecutePreparedBatch(const char* sql, const DatabaseParameter* parameters, size_t parameters_per_execution,
                             size_t execution_count) override;

    // 健康检查：GET /?query=SELECT+1
    bool Ping() override;

    // 单一 override 满足 IDbSession + IArrowReadable + IArrowWritable 的 GetLastError()
    const char* GetLastError() override { return last_error_.c_str(); }

    // 事务：ClickHouse 不支持，显式覆盖返回 -1
    int BeginTransaction() override {
        last_error_ = "ClickHouse does not support transactions";
        return -1;
    }
    int CommitTransaction() override {
        last_error_ = "ClickHouse does not support transactions";
        return -1;
    }
    int RollbackTransaction() override {
        last_error_ = "ClickHouse does not support transactions";
        return -1;
    }

 private:
    // 解析 Arrow IPC Stream 响应体
    int ParseArrowStream(const std::string& body, std::vector<std::shared_ptr<arrow::RecordBatch>>* batches);

    // 序列化 batches 为 Arrow IPC Stream
    int SerializeArrowStream(const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches, arrow::MemoryPool* pool,
                             std::shared_ptr<arrow::Buffer>* body);

    int ExecuteParameterizedHttp(const std::string& sql, const DatabaseParameter* parameters, size_t parameter_count);

    std::string exploration_query_id_;
    void KillExplorationQuery();
    std::shared_ptr<httplib::Client> snapshot_client_;
    bool insert_sent_ = false;
    std::shared_ptr<ClickHouseWriteTransport> write_transport_;
    std::string host_;
    int port_;
    std::string user_;
    std::string password_;
    std::string database_;
};

}  // namespace database
}  // namespace flowsql

#endif  // _FLOWSQL_SERVICES_DATABASE_DRIVERS_CLICKHOUSE_DRIVER_H_
