// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <framework/core/pipeline.h>
#include <framework/core/sql_aggregation.h>
#include <framework/core/sql_parser.h>
#include <framework/interfaces/iblock_stream_schema.h>
#include <rapidjson/document.h>
#include <services/database/database_plugin.h>
#include <services/database/window_sink.h>
#include <services/scheduler/scheduler_stream_window.h>
#include <tests/common/test_environment.h>
#include <cassert>

using namespace flowsql;
using namespace flowsql::database;

const std::string query =
    "SELECT app, window_start, window_end, window_status, COUNT(*) AS n, SUM(ms) AS total "
    "FROM kafka.requests GROUP BY app WINDOW TUMBLING(ts UNIT unix_ms, INTERVAL 5 MINUTE) INTO sqlite.work.windows";
const auto input = arrow::schema({arrow::field("app", arrow::utf8(), false), arrow::field("ts", arrow::int64(), false),
                                  arrow::field("ms", arrow::int64())});
const char* ddl =
    "CREATE TABLE windows(n INTEGER NOT NULL, app TEXT NOT NULL, window_status TEXT NOT NULL, "
    "window_end INTEGER NOT NULL, window_start INTEGER NOT NULL, total INTEGER)";

void Binding() {
    for (auto name : {"sqlite.work", "sqlite..t", "mysql.work.", "mysql.a.b.c", "clickhouse.work.t", "dataframe.out"})
        assert(!WindowTable::Parse(name));
    auto table = WindowTable::Parse("sqlite.work.metrics");
    assert(table && table->channel == "work" && table->table == "metrics");
    auto schema = arrow::schema({arrow::field("app", arrow::utf8(), false), arrow::field("n", arrow::int64(), false),
                                 arrow::field("mean", arrow::float64())});
    DatabasePlugin plugin;
    assert(!plugin.Option(("type=sqlite;name=work;path=" + test::WorkspacePath("binding.db")).c_str()));
    auto db = plugin.AcquireChannel("sqlite", "work");
    assert(db);
    auto stmt = SqlParser().Parse(query);
    assert(stmt.error.empty() && stmt.aggregation && stmt.dest == "sqlite.work.windows");
    AggregatePlan plan;
    std::string reason;
    assert(BindAggregation(stmt.aggregation, input, &plan, &reason));
    assert(db->ExecuteSql(ddl) == 0);
    auto real = dynamic_cast<IDatabaseTransfer&>(*db).InspectTransfer("windows").ValueOrDie();
    assert(WindowTable::Parse(stmt.dest)->Bind(*plan.output, real).ok());
    auto inspect = [&] { return dynamic_cast<IDatabaseTransfer&>(*db).InspectTransfer(table->table).ValueOrDie(); };
    assert(!table->Bind(*schema, inspect()).ok());
    assert(db->ExecuteSql("CREATE TABLE metrics(mean REAL, n INTEGER NOT NULL, app TEXT NOT NULL)") == 0);
    auto relation = inspect();
    auto insert = table->Bind(*schema, relation);
    assert(insert.ok() && insert->find("\"app\",\"n\",\"mean\"") != std::string::npos);
    auto reject = [&](TransferRelation bad, const char* field) {
        auto result = table->Bind(*schema, bad);
        assert(!result.ok() && result.status().message().find(field) != std::string::npos);
    };
    auto bad = relation;
    bad.columns[1].name = "other";
    reject(bad, "n");
    bad = relation;
    bad.nullable[0] = false;
    reject(bad, "mean");
    bad = relation;
    bad.columns[1].native_type = "SMALLINT";
    reject(bad, "n");
    bad = relation;
    bad.writable = false;
    reject(bad, "writable");
    for (auto dialect : {"mysql", "postgres"}) {
        table = WindowTable::Parse(std::string(dialect) + ".work.metrics");
        assert(table);
        relation.columns[0].native_type = table->dialect == "mysql" ? "double" : "double precision";
        relation.columns[1].native_type = "integer";
        reject(relation, "n");
        relation.columns[1].native_type = "bigint";
        auto sql = table->Bind(*schema, relation).ValueOrDie();
        assert(sql.find(table->dialect == "mysql" ? "`metrics`" : R"("public"."metrics")") != std::string::npos);
        bad = relation;
        bad.columns[2].native_type = "varchar(2)";
        reject(bad, "app");
        auto statuses = arrow::schema({arrow::field("window_status", arrow::utf8(), false)});
        TransferRelation status;
        auto varchar = table->dialect == "mysql" ? std::string("varchar") : "character varying";
        status.columns = {{"window_status", varchar + "(8)"}};
        status.nullable = {false};
        assert(!table->Bind(*statuses, status).ok());
        status.columns[0].native_type = varchar + "(9)";
        assert(table->Bind(*statuses, status).ok());
        auto counts = arrow::schema({arrow::field("n", arrow::uint64(), false)});
        status.columns = {{"n", "bigint"}};
        assert(!table->Bind(*counts, status).ok());
        status.columns[0].native_type = "bigint unsigned";
        assert(table->Bind(*counts, status).ok() == (table->dialect == "mysql"));
    }
}

void Transaction() {
    DatabasePlugin plugin;
    assert(!plugin.Option(("type=sqlite;name=work;path=" + test::WorkspacePath("write.db")).c_str()));
    auto db = plugin.AcquireChannel("sqlite", "work");
    assert(db && !db->ExecuteSql(ddl));
    auto stmt = SqlParser().Parse(query);
    AggregatePlan plan;
    std::string error;
    assert(BindAggregation(stmt.aggregation, input, &plan, &error));
    std::unique_ptr<IResultSinkWriter> writer;
    assert(!plugin.SupportsWindowTarget("sqlite.work") && !plugin.SupportsWindowTarget("clickhouse.work.t"));
    assert(plugin.SupportsWindowTarget(stmt.dest));
    assert(!plugin.CreateWriter({1, stmt.dest, "job"}, &writer));
    assert(!writer->Open(plan.output));
    arrow::Int64Builder ts, ms;
    arrow::StringBuilder app;
    assert(ts.Append(0).ok() && app.Append("a").ok() && ms.Append(9007199254740993LL).ok());
    auto data = arrow::RecordBatch::Make(
        input, 1, {app.Finish().ValueOrDie(), ts.Finish().ValueOrDie(), ms.Finish().ValueOrDie()});
    auto result = ComputeAggregation(
                      plan, [&]() -> AggregateBatch { return std::exchange(data, {}); }, 65536, [] { return false; })
                      .ValueOrDie();
    assert(!writer->Write(result) && !writer->Finish() && writer->Report().confirmed_rows == 1);
    IBatchReader* raw = nullptr;
    assert(!db->CreateReader("SELECT total FROM windows", &raw) && raw);
    auto release = [](IBatchReader* r) {
        r->Close();
        r->Release();
    };
    std::unique_ptr<IBatchReader, decltype(release)> reader(raw, release);
    const uint8_t* bytes = nullptr;
    size_t size = 0;
    assert(reader->Next(&bytes, &size) == 0);
    auto input_buffer = std::make_shared<arrow::io::BufferReader>(arrow::Buffer::Wrap(bytes, size));
    auto stream = arrow::ipc::RecordBatchStreamReader::Open(input_buffer).ValueOrDie();
    std::shared_ptr<arrow::RecordBatch> read;
    assert(stream->ReadNext(&read).ok() && read);
    assert(read->column(0)->GetScalar(0).ValueOrDie()->ToString() == "9007199254740993");
    reader.reset();
    db.reset();
    assert(plugin.Release("sqlite", "work") == EBUSY);
    writer.reset();
    assert(!plugin.Release("sqlite", "work"));
}

// A source with two input blocks. The second closes a single 257-group window.
struct Source final : IBlockStreamChannel, IBlockStreamAcknowledgement, IBlockStreamSchema, IWindowSource {
    std::string fault;
    int polls = 0, released = 0, committed = 0;
    BlockTransformRunControl control;
    const char* Category() override { return "test"; }
    const char* Name() override { return "requests"; }
    const char* Type() override { return ChannelType::kBlockStream; }
    const char* Schema() override { return ""; }
    std::shared_ptr<arrow::Schema> ArrowSchema() const override { return input; }
    int Open() override { return 0; }
    int Close() override { return 0; }
    int Flush() override { return 0; }
    bool IsOpened() const override { return true; }
    bool IsFinished() const override { return false; }
    void Cancel() override { control.Request(true); }
    int AcquireWindows(const IResultSinkWriter&, WindowBinding* binding) override {
        binding->partitions = {7};
        binding->ownership = "exclusive";
        return 0;
    }
    int CheckAssignment(const std::string&) override { return 0; }
    int DescribeWindowBatch(WindowBatch* batch) override {
        arrow::Int32Builder ids;
        assert(ids.AppendValues(std::vector<int32_t>(batch->rows->num_rows(), 7)).ok());
        batch->next_offsets[7] = polls == 1 ? 257 : 258;
        return ids.Finish(&batch->partitions).ok() ? 0 : EIO;
    }
    BlockPollEvent PollBlock(int) override {
        ++polls;
        assert(polls <= 2);
        arrow::StringBuilder app;
        arrow::Int64Builder ts, ms;
        const int n = polls == 1 ? 257 : 1;
        for (int i = 0; i < n; ++i) {
            assert(ts.Append(polls == 1 ? 0 : 300000).ok() && app.Append(std::to_string(i)).ok() &&
                   ms.AppendNull().ok());
        }
        if (polls == 2) control.Request(false);
        return {BlockPollEvent::kData,
                arrow::RecordBatch::Make(
                    input, n, {app.Finish().ValueOrDie(), ts.Finish().ValueOrDie(), ms.Finish().ValueOrDie()})};
    }
    int AcknowledgeBlock(const std::shared_ptr<arrow::RecordBatch>&) override {
        if (polls == 2 && fault == "ack") return ETIMEDOUT;
        committed = polls == 1 ? 257 : 258;
        return 0;
    }
    int ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>&) override {
        ++released;
        return 0;
    }
};

// Intercept only the receipt. Writes and commits still go to a real SQLite file.
struct Session final : IDatabaseAtomicSession {
    std::shared_ptr<IDatabaseAtomicSession> db;
    Source& source;
    int starts = 0, sends = 0, commits = 0, closes = 0;
    explicit Session(Source& s) : source(s) {}
    DatabaseAtomicStatus Begin() override {
        assert(source.polls == 2 && (source.committed == 257 || source.fault == "tail"));
        auto status = db->Begin();
        if (++starts == 2 && source.fault == "cancel") source.Cancel();
        return status;
    }
    DatabaseAtomicStatus ExecutePrepared(const char* sql, const DatabaseParameter* params, size_t n,
                                         uint64_t* affected) override {
        ++sends;
        return db->ExecutePrepared(sql, params, n, affected);
    }
    DatabaseAtomicStatus CreateReader(const char*, const DatabaseParameter*, size_t, IBatchReader**) override {
        std::abort();
    }
    DatabaseAtomicStatus ReadDatabaseTime(int64_t*) override { std::abort(); }
    DatabaseCommitResult Commit() override {
        ++commits;
        if (starts == 2 && source.fault == "rollback") {
            assert(db->Rollback().ok());
            return {{DatabaseAtomicCode::kError, "rollback"}, DatabaseCommitOutcome::kRolledBack};
        }
        auto result = db->Commit();
        assert(result.outcome == DatabaseCommitOutcome::kCommitted);
        if ((starts == 2 && source.fault == "unknown") || (starts == 3 && source.fault == "tail"))
            return {{DatabaseAtomicCode::kCommitUnknown, "lost response"}, DatabaseCommitOutcome::kUnknown};
        return result;
    }
    DatabaseAtomicStatus Rollback() override { return db->Rollback(); }
    void Cancel() override { db->Cancel(); }
    void Close() override {
        ++closes;
        db->Close();
    }
};

void Interruption(const std::string& fault) {
    DatabasePlugin plugin;
    assert(!plugin.Option(("type=sqlite;name=work;path=" + test::WorkspacePath(fault + ".db")).c_str()));
    auto db = plugin.AcquireChannel("sqlite", "work");
    assert(db && !db->ExecuteSql(ddl));
    Source source;
    source.fault = fault;
    auto session = std::make_shared<Session>(source);
    assert(dynamic_cast<IDatabaseAtomicTarget&>(*db).AcquireAtomicSession({}, &session->db).ok());
    auto stmt = SqlParser().Parse(query);
    auto writer = MakeWindowWriter(*WindowTable::Parse(stmt.dest), db, session);
    scheduler::StreamWindowExecution run;
    assert(!run.Bind(stmt.aggregation, &source, writer.get(), &source.control));
    assert(!run.Acquire(&source, writer.get()));
    source.control.BindWake([&] {
        if (source.control.cancel_requested) writer->Cancel();
    });
    assert(run.Run(&source, writer.get(), &source.control, [] {}) != 0);
    source.control.BindWake({});
    auto report = writer->Report();
    writer.reset();
    bool ack = fault == "ack", tail = fault == "tail", cancel = fault == "cancel", rollback = fault == "rollback";
    assert(source.polls == 2 && source.released == 2 && session->closes == 1);
    assert(session->starts == (tail ? 3 : 2) &&
           session->sends == (cancel ? 1
                              : tail ? 3
                                     : 2) &&
           session->commits == session->sends);
    assert(report.input_rows == (tail ? 258 : 257) && report.confirmed_rows == (ack || tail ? 257 : 256));
    assert(report.rolled_back_rows == rollback && report.not_sent_rows == cancel &&
           report.unknown_rows == (fault == "unknown" || tail));
    assert(report.input_rows ==
           report.confirmed_rows + report.rolled_back_rows + report.not_sent_rows + report.unknown_rows);
    if (ack)
        assert(run.stage == "source_ack" && run.code == "WINDOW_COMMIT_UNKNOWN");
    else if (cancel)
        assert(run.stage == "cancel");
    else
        assert(report.stage == "sink_commit");
    rapidjson::Document summary;
    summary.Parse(run.Summary().c_str());
    assert(source.committed == (tail ? 258 : 257) &&
           summary["acknowledged_offsets"][0]["next_offset"].GetInt() == source.committed);
    if (tail)
        assert(summary["pending_offsets"].Empty());
    else
        assert(summary["pending_offsets"][0]["next_offset"].GetInt() == 258);
    const auto& page = summary["last_delivery"];
    assert(page["source_batch"].GetInt() == 2 && page["first_row"].GetInt() == (tail ? 258 : 257));
    assert(page["window_start"].GetInt() == (tail ? 300000 : 0) &&
           page["window_end"].GetInt() == (tail ? 600000 : 300000));
    assert(page["window_status"] == (tail ? "stopped" : "watermark") && page["confirmed_rows"].GetInt() == int(ack));
    auto sql = std::string("SELECT COUNT(*), COUNT(total), COUNT(DISTINCT app) FROM windows");
    IBatchReader* reader = nullptr;
    assert(!db->CreateReader(sql.c_str(), &reader));
    const uint8_t* data;
    size_t size;
    assert(!reader->Next(&data, &size));
    {
        auto buffer = std::make_shared<arrow::io::BufferReader>(arrow::Buffer::Wrap(data, size));
        auto stream = arrow::ipc::RecordBatchStreamReader::Open(buffer).ValueOrDie();
        std::shared_ptr<arrow::RecordBatch> batch;
        assert(stream->ReadNext(&batch).ok() && batch);
        auto value = [&](int i) { return batch->column(i)->GetScalar(0).ValueOrDie()->ToString(); };
        assert(value(0) == (tail                 ? "258"
                            : cancel || rollback ? "256"
                                                 : "257") &&
               value(1) == "0" && value(2) == (cancel || rollback ? "256" : "257"));
    }
    reader->Close();
    reader->Release();
}
int main() {
    Binding();
    Transaction();
    for (auto fault : {"cancel", "rollback", "unknown", "ack", "tail"}) Interruption(fault);
}
