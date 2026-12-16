// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/io/memory.h>
#include <arrow/ipc/reader.h>
#include <framework/core/channel_adapter.h>
#include <framework/core/dataframe_channel.h>
#include <framework/interfaces/ichannel_registry.h>
#include <framework/interfaces/idatabase_factory.h>
#include <framework/interfaces/ioperator_catalog.h>
#include <framework/interfaces/ischeduler_control_service.h>
#include <tests/common/test_environment.h>
#include <cassert>
#include <common/channel_dataset.hpp>
#include <common/loader.hpp>
#include <iostream>
#include <numeric>

using namespace flowsql;
namespace {
// Record the actual rows crossing the driver boundary before materialization or operator execution.
class ObservedReader final : public IBatchReader, public IDatabaseResultBinding {
 public:
    ObservedReader(IBatchReader* inner, std::vector<int64_t>& rows) : inner_(inner), rows_(rows) {}
    int BindResultColumns(const std::vector<DatabaseResultColumn>& columns) override {
        return dynamic_cast<IDatabaseResultBinding&>(*inner_).BindResultColumns(columns);
    }
    int GetSchema(const uint8_t** data, size_t* size) override { return inner_->GetSchema(data, size); }
    int Next(const uint8_t** data, size_t* size) override {
        int rc = inner_->Next(data, size);
        if (rc) return rc;
        auto buffer = std::make_shared<arrow::Buffer>(*data, *size);
        auto stream =
            arrow::ipc::RecordBatchStreamReader::Open(std::make_shared<arrow::io::BufferReader>(buffer)).ValueOrDie();
        while (auto batch = stream->Next().ValueOrDie()) rows_.push_back(batch->num_rows());
        return 0;
    }
    void Cancel() override { inner_->Cancel(); }
    void Close() override { inner_->Close(); }
    const char* GetLastError() override { return inner_->GetLastError(); }
    void Release() override {
        inner_->Release();
        delete this;
    }

 private:
    IBatchReader* inner_;
    std::vector<int64_t>& rows_;
};

// Count both real read paths immediately before dispatch, including failed requests.
class ObservedChannel final : public IDatabaseChannel {
 public:
    ObservedChannel(std::shared_ptr<IDatabaseChannel> db, std::vector<std::string>& queries, std::vector<int64_t>& rows)
        : db_(std::move(db)), queries_(queries), rows_(rows) {}
    const char* Category() override { return db_->Category(); }
    const char* Name() override { return db_->Name(); }
    const char* Type() override { return db_->Type(); }
    const char* Schema() override { return db_->Schema(); }
    int Open() override { return db_->Open(); }
    int Close() override { return db_->Close(); }
    bool IsOpened() const override { return db_->IsOpened(); }
    int Flush() override { return db_->Flush(); }
    bool IsConnected() override { return db_->IsConnected(); }
    const char* GetLastError() override { return db_->GetLastError(); }
    int CreateReader(const char* query, IBatchReader** reader) override {
        queries_.emplace_back(query);
        int rc = db_->CreateReader(query, reader);
        if (!rc) *reader = new ObservedReader(*reader, rows_);
        return rc;
    }
    int ExecuteQueryArrow(const char* query, std::vector<std::shared_ptr<arrow::RecordBatch>>* batches) override {
        queries_.emplace_back(query);
        int rc = db_->ExecuteQueryArrow(query, batches);
        if (!rc)
            for (const auto& batch : *batches) rows_.push_back(batch->num_rows());
        return rc;
    }
    int CreateArrowReader(const char* query, IArrowReader** reader) override {
        queries_.emplace_back(query);
        return db_->CreateArrowReader(query, reader);
    }
    int ExecuteSql(const char* query) override {
        queries_.emplace_back(query);
        return db_->ExecuteSql(query);
    }
    int CreateWriter(const char* table, IBatchWriter** writer) override { return db_->CreateWriter(table, writer); }
    int CreateArrowWriter(const char* table, IArrowWriter** writer) override {
        return db_->CreateArrowWriter(table, writer);
    }
    int WriteArrowBatches(const char* table, const std::vector<std::shared_ptr<arrow::RecordBatch>>& batches) override {
        return db_->WriteArrowBatches(table, batches);
    }

 private:
    std::shared_ptr<IDatabaseChannel> db_;
    std::vector<std::string>& queries_;
    std::vector<int64_t>& rows_;
};

struct LeaseRecorder final : IDatabaseChannelLeaseProvider {
    IDatabaseChannelLeaseProvider* provider = nullptr;
    std::vector<std::string> queries;
    std::vector<int64_t> rows;
    std::shared_ptr<IDatabaseChannel> AcquireChannel(const char* type, const char* name) override {
        auto channel = provider->AcquireChannel(type, name);
        if (!channel) return {};
        return std::make_shared<ObservedChannel>(std::move(channel), queries, rows);
    }
};

std::string Options(const std::string& type) {
    std::string option = "type=" + type + ";name=work";
    for (const auto& [key, value] : test::DriverParameters(type)) {
        if (key == "password") {
            // DatabasePlugin logs its option string before expanding the reference.
            const auto variable = "FLOWSQL_NATIVE_QUERY_" + type;
            assert(setenv(variable.c_str(), value.c_str(), 1) == 0);
            option += ";password=${" + variable + "}";
        } else
            option += ";" + key + "=" + value;
    }
    return option;
}

void CheckBackend(const std::string& type, LeaseRecorder& recorder, ISchedulerControlService* scheduler,
                  IChannelRegistry* registry) {
    auto db = recorder.provider->AcquireChannel(type.c_str(), "work");
    assert(db && db->Open() == 0);
    const auto table = "native_requests_" + std::to_string(getpid());
    const auto prefix = type + ".work.";
    const std::string columns =
        type == "clickhouse" ? "(ms Int64) ENGINE = MergeTree() ORDER BY ms" : "(ms BIGINT PRIMARY KEY)";
    assert(db->ExecuteSql(("CREATE TABLE " + table + columns).c_str()) >= 0);
    assert(db->ExecuteSql(("INSERT INTO " + table + " VALUES (1),(2),(3)").c_str()) >= 0);
    auto execute = [&](const std::string& sql, bool success, const std::vector<std::string>& expected) {
        dataset::Json request(rapidjson::kObjectType);
        dataset::Set(request, "sql", sql, request.GetAllocator());
        recorder.queries.clear();
        recorder.rows.clear();
        std::string response;
        auto rc = scheduler->ExecuteBatch(dataset::Encode(request), &response);
        if ((rc == 0) != success || recorder.queries != expected) {
            std::cerr << type << " " << sql << " rc=" << rc << " calls=" << recorder.queries.size() << "\n";
            for (const auto& q : recorder.queries) std::cerr << q << "\n";
            if (rc != 0) std::cerr << response << "\n";
        }
        assert((rc == 0) == success && recorder.queries == expected);
        if (!success) {
            assert(!registry->Get("native_failed"));
            if (!expected.empty()) {
                dataset::Json error;
                error.Parse(response.c_str());
                assert(dataset::Get(error, "error_stage") == "execute");
            }
        }
    };
    const std::string pass = " USING builtin.passthrough";
    auto compare = [&](const std::string& projection, const std::string& relation, const std::string& tail,
                       std::vector<DatabaseResultColumn> sqlite_columns = {}) {
        const std::string head = "SELECT " + projection + " FROM ";
        const auto native = head + relation + tail;
        DataFrameChannel direct("_native", "direct");
        std::string issue;
        assert(direct.Open() == 0);
        if (type != "sqlite") sqlite_columns.clear();
        int rc = ChannelAdapter::ReadToDataFrame(db.get(), native.c_str(), &direct, &issue, sqlite_columns);
        if (rc) std::cerr << native << " " << issue << "\n";
        assert(rc == 0);
        DataFrame expected;
        assert(direct.Read(&expected) == 0);
        if (relation == table) assert(expected.RowCount() > 0);
        for (const std::string& stage : {std::string(), pass}) {
            execute(head + prefix + relation + tail + "\n" + stage + " INTO dataframe.native_result", true, {native});
            auto output = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("native_result"));
            DataFrame result;
            assert(output && output->Read(&result) == 0);
            assert(result.ToArrow()->Equals(*expected.ToArrow()));
            assert(std::accumulate(recorder.rows.begin(), recorder.rows.end(), int64_t{0}) == expected.RowCount());
            if (relation != table) {
                std::cout << type << " " << native << stage << " batches:";
                for (auto rows : recorder.rows) std::cout << " " << rows;
                std::cout << std::endl;
            }
            if (projection.find("AS adjusted") != std::string::npos) {
                assert(result.RowCount() == 3);
                for (int i = 0; i < 3; ++i)
                    assert(result.ToArrow()->GetColumnByName("adjusted")->GetScalar(i).ValueOrDie()->ToString() ==
                           std::to_string(i + 2));
            }
        }
        return expected.ToArrow();
    };
    for (const std::string expr : {"ms+1", "ms + 1", "ms\n +\n 1"})
        compare(expr + " AS adjusted", table, " ORDER BY ms");
    compare("'FROM a; INTO b' AS label", table, "");
    compare("CASE WHEN ms>0 THEN abs((ms + 1)) ELSE 0 END AS adjusted, 'FROM a; INTO b' AS label", table,
            " /* THEN INTO */ WHERE ms<=3 ORDER BY ms");
    const std::string q = type == "mysql" || type == "clickhouse" ? "`" : "\"";
    compare(q + "ms" + q + " AS " + q + "FROM" + q, q + table + q, " ORDER BY ms LIMIT 2");
    compare("a.ms + 1 AS adjusted", table, " AS a JOIN " + table + " AS b USING (ms) ORDER BY a.ms");
    compare("ms, max(ms) AS highest", table, " GROUP BY ms HAVING max(ms)>0 ORDER BY ms LIMIT 2");
    compare("ms, row_number() OVER w AS seq", table, " WINDOW w AS (ORDER BY ms) ORDER BY ms");
    compare("ms", table, " ORDER BY ms -- INTO hidden\nLIMIT 2");
    compare("ms", table, " ORDER BY ms -- INTO hidden");
    for (const auto& stage : {std::string(), pass}) {
        const auto head = "SELECT missing_column FROM ";
        execute(head + prefix + table + stage + " INTO dataframe.native_failed", false, {head + table});
    }
    const auto facts = table + "_facts";
    const std::string definition = type == "clickhouse" ? "(app String,ms Nullable(Int64),wide Int64) ENGINE=Memory"
                                                        : "(app VARCHAR(12),ms BIGINT,wide BIGINT)";
    assert(db->ExecuteSql(("CREATE TABLE " + facts + definition).c_str()) >= 0);
    assert(db->ExecuteSql(("INSERT INTO " + facts +
                           " VALUES ('a',10,9007199254740993),('a',NULL,2),('a',20,0),('A',7,0),('a ',5,0)")
                              .c_str()) >= 0);
    for (const std::string having : {"", " HAVING COUNT(*) > 0"}) {
        auto means = compare("app, AVG(ms) AS latency", facts, " WHERE ms >= 10 GROUP BY app" + having);
        assert(means->num_rows() == 1 && means->column(1)->GetScalar(0).ValueOrDie()->ToString() == "15");
        if (type == "sqlite") assert(means->column(1)->type_id() == arrow::Type::DOUBLE);
    }
    auto count = compare("COUNT(*) AS n", facts, "", {{0, arrow::int64(), false}});
    assert(count->num_rows() == 1 && count->column(0)->GetScalar(0).ValueOrDie()->ToString() == "5");
    compare("app, COUNT(*) AS n, COUNT(ms) AS valid, SUM(ms) AS total, MIN(ms) AS low, MAX(ms) AS high", facts,
            " GROUP BY app ORDER BY app", {{1, arrow::int64(), false}, {2, arrow::int64(), false}});
    auto empty = compare("app, AVG(ms) AS latency", facts, " WHERE ms < 0 GROUP BY app", {{1, arrow::float64(), true}});
    assert(empty->num_rows() == 0);
    auto nulls = compare(
        "COUNT(*) AS n, SUM(ms) AS total, MIN(ms) AS low, MAX(ms) AS high", facts, " WHERE ms < 0",
        {{0, arrow::int64(), false}, {1, arrow::int64(), true}, {2, arrow::int64(), true}, {3, arrow::int64(), true}});
    assert(nulls->num_rows() == 1 && nulls->column(0)->GetScalar(0).ValueOrDie()->ToString() == "0");
    auto wide = compare("MAX(wide) AS exact_value", facts, "");
    assert(wide->column(0)->GetScalar(0).ValueOrDie()->ToString() == "9007199254740993");
    const std::string invalid = "SELECT SUM(no_such_field) FROM ";
    DataFrameChannel failed("_native", "error");
    std::string error;
    assert(failed.Open() == 0);
    assert(ChannelAdapter::ReadToDataFrame(db.get(), (invalid + facts).c_str(), &failed, &error) != 0);
    assert(!error.empty());
    execute(invalid + prefix + facts + " INTO dataframe.native_failed", false, {invalid + facts});
    assert(recorder.rows.empty());
    assert(db->ExecuteSql(("DROP TABLE " + facts).c_str()) >= 0);
    const auto source = "SELECT * FROM " + prefix + table;
    for (const auto& invalid :
         {"SELECT * FROM " + type + ".missing." + table,
          source + " JOIN (" + type + ".other." + table + ") AS b USING (ms)", source + " INTO dataframe..foo",
          source + " INTO dataframe.", source + " JOIN " + type + ".other." + table + " AS b USING (ms)",
          source + " USING (ms)", source + " USING", source + pass + " THEN", source + pass + " WHERE",
          source + pass + " WHERE ms >", source + " INTO", source + "; " + source, "SELECT * FROM " + type + ".work",
          "SELECT * FROM " + type + ".work" + pass}) {
        execute(invalid, false, {});
    }
    assert(db->ExecuteSql(("DROP TABLE " + table).c_str()) >= 0);
    std::cout << "[PASS] native " << type << "\n";
}
}  // namespace

int main() {
    LeaseRecorder recorder;
    auto* loader = PluginLoader::Single();
    struct Owner {
        PluginLoader* loader;
        ~Owner() { loader->Unload(); }
    } owner{loader};
    loader->Regist(IID_DATABASE_CHANNEL_LEASE_PROVIDER, static_cast<IDatabaseChannelLeaseProvider*>(&recorder));
    const char* libraries[] = {"libflowsql_config_channel.so", "libflowsql_database.so", "libflowsql_builtin.so",
                               "libflowsql_catalog.so", "libflowsql_scheduler.so"};
    const auto config = "db_path=" + test::WorkspacePath("native_config.db");
    const auto catalog =
        "data_dir=" + test::WorkspacePath("frames") + ";operator_db_path=" + test::WorkspacePath("catalog.db");
    const auto scheduler = "result_dir=" + test::WorkspacePath("results");
    const auto database = "type=sqlite;name=work;path=" + test::WorkspacePath("native.db") + "|" + Options("mysql") +
                          "|" + Options("postgres") + "|" + Options("clickhouse");
    const char* options[] = {config.c_str(), database.c_str(), nullptr, catalog.c_str(), scheduler.c_str()};
    assert(loader->Load(get_absolute_process_path(), libraries, options, 5) == 0);
    loader->Traverse(IID_DATABASE_CHANNEL_LEASE_PROVIDER, [&](void* value) {
        auto* provider = static_cast<IDatabaseChannelLeaseProvider*>(value);
        if (provider != &recorder) recorder.provider = provider;
        return 0;
    });
    assert(recorder.provider && loader->StartAll() == 0);
    auto* directory = static_cast<IOperatorCatalog*>(loader->First(IID_OPERATOR_CATALOG));
    auto* service = static_cast<ISchedulerControlService*>(loader->First(IID_SCHEDULER_CONTROL_SERVICE));
    auto* registry = static_cast<IChannelRegistry*>(loader->First(IID_CHANNEL_REGISTRY));
    assert(service && registry && directory && directory->SetActive("builtin", "passthrough", true) == 0);
    for (const std::string type : {"sqlite", "mysql", "postgres", "clickhouse"})
        CheckBackend(type, recorder, service, registry);
}
