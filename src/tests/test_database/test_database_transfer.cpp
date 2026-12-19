// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/util/byte_size.h>
#include <framework/interfaces/idatabase_factory.h>
#include <framework/interfaces/idatabase_transfer.h>
#include <framework/interfaces/ischeduler_control_service.h>
#include <tests/common/test_environment.h>
#include <cassert>
#include <common/channel_dataset.hpp>
#include <common/loader.hpp>
#include <iostream>
#include <thread>
using namespace flowsql;

int main() {
    auto* loader = PluginLoader::Single();
    struct Owner {
        PluginLoader* loader;
        ~Owner() { loader->Unload(); }
    } owner{loader};
    auto options = "type=sqlite;name=work;path=" + test::WorkspacePath("transfer.db");
    for (const std::string type : {"mysql", "postgres", "clickhouse"}) {
        auto parameters = test::DriverParameters(type);
        auto variable = "FLOWSQL_TRANSFER_" + type;
        assert(setenv(variable.c_str(), parameters.at("password").c_str(), 1) == 0);
        parameters["password"] = "${" + variable + "}";
        options += "|type=" + type + ";name=work";
        for (auto& [key, value] : parameters) options += ";" + key + "=" + value;
    }
    options += "|type=sqlite;name=other;path=" + test::WorkspacePath("other.db") +
               "|type=sqlite;name=alias;path=" + test::WorkspacePath("transfer.db");
    const auto config = "db_path=" + test::WorkspacePath("config.db");
    const auto catalog =
        "data_dir=" + test::WorkspacePath("frames") + ";operator_db_path=" + test::WorkspacePath("catalog.db");
    const auto scheduler = "result_dir=" + test::WorkspacePath("results");
    const char* libs[] = {"libflowsql_config_channel.so", "libflowsql_database.so", "libflowsql_builtin.so",
                          "libflowsql_catalog.so", "libflowsql_scheduler.so"};
    const char* args[] = {config.c_str(), options.c_str(), nullptr, catalog.c_str(), scheduler.c_str()};
    assert(loader->Load(get_absolute_process_path(), libs, args, 5) == 0 && loader->StartAll() == 0);
    auto* service = static_cast<ISchedulerControlService*>(loader->First(IID_SCHEDULER_CONTROL_SERVICE));
    assert(service);
    auto* leases = static_cast<IDatabaseChannelLeaseProvider*>(loader->First(IID_DATABASE_CHANNEL_LEASE_PROVIDER));
    assert(leases);
    for (const std::string type : {"sqlite", "mysql", "postgres", "clickhouse"}) {
        auto db = leases->AcquireChannel(type.c_str(), "work");
        assert(db);
        auto& transfer = dynamic_cast<IDatabaseTransfer&>(*db);
        const auto table = "bt_" + std::to_string(getpid());
        auto exec = [&](const std::string& sql) {
            if (db->ExecuteSql(sql.c_str()) < 0) {
                std::cerr << type << ": " << db->GetLastError() << std::endl;
                std::abort();
            }
        };
        exec("CREATE TABLE " + table +
             (type == "clickhouse" ? " (id Int64,v Nullable(String)) ENGINE=MergeTree ORDER BY id"
                                   : " (id BIGINT,v TEXT)"));
        const auto meta = transfer.InspectTransfer(table);
        if (!meta.ok()) std::cerr << meta.status() << std::endl;
        assert(meta.ok() && meta->columns.size() == 2 && !meta->identity.empty());
        for (int i = 0; i < 8; ++i) {
            auto sql = "INSERT INTO " + table + " VALUES ";
            for (int j = 0; j < 500; ++j) {
                int k = i * 500 + j;
                if (j) sql += ",";
                sql += "(" + std::to_string(9007199254740993LL + k) + "," +
                       (k % 3 ? "'" + std::string(128, 'x') + "'" : "NULL") + ")";
            }
            exec(sql);
        }
        const auto query = "SELECT id,v FROM " + table + " ORDER BY id";
        for (bool stop : {true, false}) {
            int bound = 0, writes = 0, rows = 0;
            std::function<void()> wake;
            TransferReadStats stats;
            TransferConsumer consumer;
            consumer.bind = [&](auto schema) {
                assert(schema->num_fields() == 2 && schema->field(0)->type()->id() == arrow::Type::INT64);
                ++bound;
                return arrow::Status::OK();
            };
            consumer.interrupted = [] { return false; };
            consumer.wake = [&](auto callback) { wake = std::move(callback); };
            consumer.write = [&](const std::shared_ptr<arrow::RecordBatch>& batch) {
                assert(bound == 1 && batch->num_rows() > 0);
                assert(arrow::util::ReferencedBufferSize(*batch).ValueOrDie() <= TransferLimits{}.batch_bytes);
                if (!writes && !stop) {
                    const auto fetched = stats.fetches;
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    assert(fetched && fetched == stats.fetches);
                }
                ++writes;
                auto& ids = static_cast<const arrow::Int64Array&>(*batch->column(0));
                for (int i = 0; i < batch->num_rows(); ++i, ++rows) {
                    assert(ids.Value(i) == 9007199254740993LL + rows);
                    assert(batch->column(1)->IsNull(i) == (rows % 3 == 0));
                }
                return stop ? arrow::Status::Cancelled("downstream") : arrow::Status::OK();
            };
            auto result = transfer.ReadTransfer(query, {}, consumer, &stats);
            if (!result.ok() && !result.IsCancelled()) std::cerr << type << ": " << result << std::endl;
            assert(!wake && bound == 1 && stats.fetches > 0);
            if (stop)
                assert(result.IsCancelled() && writes == 1 && rows < 4000);
            else
                assert(result.ok() && writes > 1 && rows == 4000);
        }
        const auto run = [&](std::string target, std::string where = "", bool success = true) {
            dataset::Json req(rapidjson::kObjectType);
            dataset::Set(
                req, "sql",
                "SELECT id,v FROM " + type + ".work." + table + where + " INTO " + target + " WITH result='summary'",
                req.GetAllocator());
            std::string rsp;
            auto code = service->ExecuteBatch(dataset::Encode(req), &rsp);
            if ((code == 0) != success) std::cerr << rsp << std::endl;
            assert((code == 0) == success);
            dataset::Json doc;
            doc.Parse(rsp.c_str());
            assert(doc.HasMember("result"));
            const auto& report = doc["result"]["publication"];
            assert(report["read_rows"].GetUint64() ==
                   report["confirmed_rows"].GetUint64() + report["rolled_back_rows"].GetUint64() +
                       report["not_sent_rows"].GetUint64() + report["unknown_rows"].GetUint64());
            assert(report["accounted_peak_bytes"].GetInt64() <= report["budget_bytes"].GetInt64());
            if (success && where.empty()) {
                assert(report["pending_peak_bytes"].GetInt64() > 0);
                assert(report["first_confirmation_us"].GetInt64() >= report["first_batch_us"].GetInt64());
                assert(report["accounted_peak_bytes"].GetInt64() >= report["pending_peak_bytes"].GetInt64());
                assert(report["confirmed_batches"].GetUint64() > 1);
            }
            if (success) assert(report["confirmed_rows"].GetUint64() == (where.empty() ? 4000 : 0));
        };
        if (type == "sqlite") {
            run("sqlite.alias." + table, "", false);
            exec("CREATE TABLE " + table + "_bad (id TEXT,v TEXT)");
            run("sqlite.work." + table + "_bad", "", false);
            exec("DROP TABLE " + table + "_bad");
        }
        if (type == "sqlite" || type == "postgres") {
            exec("CREATE TABLE " + table + "_large (id INTEGER,v TEXT)");
            exec("INSERT INTO " + table + "_large VALUES(1," +
                 (type == "sqlite" ? "printf('%150000s','x')" : "repeat('x',150000)") + ")");
            TransferReadStats stats;
            TransferConsumer reject;
            reject.bind = [](auto) { return arrow::Status::OK(); };
            reject.write = [](auto) {
                std::abort();
                return arrow::Status::OK();
            };
            reject.wake = [](auto) {};
            reject.interrupted = [] { return false; };
            auto status = transfer.ReadTransfer("SELECT * FROM " + table + "_large", {}, reject, &stats);
            assert(!status.ok());
            assert(stats.driver_peak < TransferLimits{}.batch_bytes);
            exec("DROP TABLE " + table + "_large");
        }
        std::vector<std::string> sinks = type == "sqlite"
                                             ? std::vector<std::string>{"sqlite.other", "clickhouse.work"}
                                             : std::vector<std::string>{type == "mysql"      ? "postgres.work"
                                                                        : type == "postgres" ? "mysql.work"
                                                                                             : "sqlite.work"};
        for (auto& sink : sinks) {
            auto pos = sink.find('.');
            auto dst = leases->AcquireChannel(sink.substr(0, pos).c_str(), sink.substr(pos + 1).c_str());
            auto name = table + "_copy";
            run(sink + "." + name);
            run(sink + "." + name, " WHERE id < 0");
            int seen = 0;
            TransferConsumer reader;
            reader.interrupted = [] { return false; };
            reader.wake = [](auto) {};
            reader.bind = [](auto) { return arrow::Status::OK(); };
            reader.write = [&](auto batch) {
                auto& ids = static_cast<const arrow::Int64Array&>(*batch->column(0));
                auto& values = static_cast<const arrow::StringArray&>(*batch->column(1));
                for (int i = 0; i < batch->num_rows(); ++i, ++seen) {
                    assert(ids.Value(i) == 9007199254740993LL + seen);
                    assert(seen % 3 ? values.GetString(i) == std::string(128, 'x') : values.IsNull(i));
                }
                return arrow::Status::OK();
            };
            TransferReadStats stats;
            auto check = dynamic_cast<IDatabaseTransfer&>(*dst).ReadTransfer(
                "SELECT id,v FROM " + name + " ORDER BY id", {}, reader, &stats);
            assert(check.ok() && seen == 4000);
            assert(dst->ExecuteSql(("DROP TABLE " + name).c_str()) >= 0);
        }
        exec("DROP TABLE " + table);
        std::cout << "PASS " << type << std::endl;
    }
}
