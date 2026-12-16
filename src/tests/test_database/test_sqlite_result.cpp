// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <framework/interfaces/idatabase_result_binding.h>
#include <services/database/drivers/sqlite_batch_reader.h>
#include <services/database/drivers/sqlite_driver.h>

#include <dlfcn.h>
#include <services/database/database_plugin.h>
#include <cassert>
#include <common/loader.hpp>
#include <string>

// Count the actual SQLite calls in this executable, without instrumentation in the timed plugin.
namespace {
struct Calls {
    int runs = 0;
    int rows = 0;
    int types = 0;
    int last = -1;
};
thread_local Calls* counter = nullptr;
}  // namespace

extern "C" __attribute__((visibility("default"))) int sqlite3_step(sqlite3_stmt* stmt) {
    static auto step = reinterpret_cast<decltype(&sqlite3_step)>(dlsym(RTLD_NEXT, "sqlite3_step"));
    int rc = step(stmt);
    if (counter && rc == SQLITE_ROW) {
        ++counter->rows;
        counter->last = -1;
    }
    if (counter && rc == SQLITE_DONE) counter->runs += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_RUN, 0);
    return rc;
}

extern "C" __attribute__((visibility("default"))) int sqlite3_column_type(sqlite3_stmt* stmt, int i) {
    static auto type = reinterpret_cast<decltype(&sqlite3_column_type)>(dlsym(RTLD_NEXT, "sqlite3_column_type"));
    if (counter) {
        assert(counter->rows && i > counter->last);
        counter->last = i;
        ++counter->types;
    }
    return type(stmt, i);
}

namespace flowsql::database {
struct SqliteReaderProbe {
    static void Configure(IBatchReader* reader, int size, arrow::MemoryPool* pool = arrow::default_memory_pool()) {
        auto& r = dynamic_cast<SqliteBatchReader&>(*reader);
        r.batch_size_ = size;
        r.pool_ = pool;
    }
    static void Check(IBatchReader* reader, int rows, int64_t bytes) {
        auto& r = dynamic_cast<SqliteBatchReader&>(*reader);
        assert(r.rows_ == rows && r.probe_bytes_ == bytes);
        assert(sqlite3_stmt_status(r.stmt_, SQLITE_STMTSTATUS_RUN, 0) == (rows ? 1 : 0));
    }
    static void Released(IBatchReader* reader) {
        auto& r = dynamic_cast<SqliteBatchReader&>(*reader);
        assert(!r.cursor_ && !r.pending_ && r.rows_ == 0);
        assert(!sqlite3_next_stmt(r.db_, nullptr));
    }
    static void InterruptProbe(IBatchReader* reader) {
        auto& r = dynamic_cast<SqliteBatchReader&>(*reader);
        sqlite3_progress_handler(
            r.db_, 100,
            [](void* p) {
                auto& r = *static_cast<SqliteBatchReader*>(p);
                sqlite3_progress_handler(r.db_, 0, nullptr, nullptr);
                r.Cancel();
                return 1;
            },
            &r);
    }
};
}  // namespace flowsql::database

namespace {
using namespace flowsql;
using namespace flowsql::database;

struct Release {
    void operator()(IBatchReader* reader) const {
        reader->Close();
        reader->Release();
    }
};

struct Query {
    std::unique_ptr<IBatchReader, Release> reader;

    template <typename Source>
    Query(Source* source, const char* sql, const std::vector<DatabaseResultColumn>& columns = {}) {
        IBatchReader* raw = nullptr;
        assert(source->CreateReader(sql, &raw) == 0);
        reader.reset(raw);
        if (!columns.empty()) {
            auto* binding = dynamic_cast<IDatabaseResultBinding*>(raw);
            assert(binding && binding->BindResultColumns(columns) == 0);
        }
    }

    std::shared_ptr<arrow::Schema> Schema() {
        const uint8_t* data;
        size_t size;
        assert(reader->GetSchema(&data, &size) == 0);
        return Decode(data, size)->schema();
    }

    std::shared_ptr<arrow::RecordBatch> Next() {
        const uint8_t* data;
        size_t size;
        int rc = reader->Next(&data, &size);
        assert(rc == 0 || rc == 1);
        if (rc == 1) return nullptr;
        auto batch = Decode(data, size)->Next().ValueOrDie();
        assert(batch && batch->ValidateFull().ok());
        return batch;
    }

    void Fail(const char* reason, bool at_schema = true) {
        const uint8_t* data;
        size_t size;
        assert((at_schema ? reader->GetSchema(&data, &size) : reader->Next(&data, &size)) < 0);
        const std::string error = reader->GetLastError();
        assert(error.find(reason) != std::string::npos);
        SqliteReaderProbe::Released(reader.get());
        assert(reader->Next(&data, &size) < 0 && !data && !size && error == reader->GetLastError());
    }

    static std::shared_ptr<arrow::ipc::RecordBatchStreamReader> Decode(const uint8_t* data, size_t size) {
        auto buffer = arrow::Buffer::FromString(std::string(reinterpret_cast<const char*>(data), size));
        return arrow::ipc::RecordBatchStreamReader::Open(std::make_shared<arrow::io::BufferReader>(buffer))
            .ValueOrDie();
    }
};

void Expressions(IBatchReadable* source) {
    Calls counts;
    counter = &counts;
    Query q(source,
            "SELECT i,i+9007199254740992 AS big,CASE WHEN i>=1025 THEN 15.0 END AS latency,"
            "'001' AS code,x'00FF00' AS bytes FROM t ORDER BY i");
    auto schema = q.Schema();
    assert(schema->field(1)->type()->id() == arrow::Type::INT64);
    assert(schema->field(2)->type()->id() == arrow::Type::DOUBLE && schema->field(2)->nullable());
    assert(schema->field(3)->type()->id() == arrow::Type::STRING);
    assert(schema->field(4)->type()->id() == arrow::Type::BINARY);
    assert(q.Schema()->Equals(*schema));
    SqliteReaderProbe::Check(q.reader.get(), 1025, 1025 * (8 + 8 + 3 + 3) + 8);
    assert(counts.rows == 1025 && counts.types == 1025 * 5);
    int64_t i = 0;
    int batches = 0;
    while (auto batch = q.Next()) {
        ++batches;
        assert(batch->schema()->Equals(*schema));
        for (int row = 0; row < batch->num_rows(); ++row) {
            ++i;
            assert(static_cast<const arrow::Int64Array&>(*batch->column(0)).Value(row) == i);
            assert(static_cast<const arrow::Int64Array&>(*batch->column(1)).Value(row) == i + 9007199254740992LL);
            const auto& latency = static_cast<const arrow::DoubleArray&>(*batch->column(2));
            assert(latency.IsNull(row) == (i < 1025));
            if (i >= 1025) assert(latency.Value(row) == 15.0);
            assert(static_cast<const arrow::StringArray&>(*batch->column(3)).GetView(row) == "001");
            assert(static_cast<const arrow::BinaryArray&>(*batch->column(4)).GetView(row) ==
                   std::string_view("\0\xff\0", 3));
        }
    }
    assert(batches >= 2 && i == 5000);
    assert(counts.rows == 5000 && counts.types == 5000 * 5 && counts.runs == 1);
    counter = nullptr;
    SqliteReaderProbe::Released(q.reader.get());
}

void Bound(IBatchReadable* source) {
    const std::vector<DatabaseResultColumn> columns{{0, arrow::int64(), false}, {1, arrow::float64(), true}};
    Query empty(source, "SELECT count(*) AS x,avg(i) AS x FROM t WHERE 0 GROUP BY i", columns);
    auto schema = empty.Schema();
    SqliteReaderProbe::Check(empty.reader.get(), 0, 0);
    assert(!schema->field(0)->nullable() && schema->field(1)->nullable());
    assert(schema->field(0)->type()->id() == arrow::Type::INT64 &&
           schema->field(1)->type()->id() == arrow::Type::DOUBLE);
    assert(!empty.Next());
    Query nulls(source, "SELECT count(*) AS x,avg(i) AS x FROM t WHERE 0", columns);
    assert(nulls.Schema()->Equals(*schema));
    auto row = nulls.Next();
    assert(row->num_rows() == 1 && row->column(1)->IsNull(0));
    assert(static_cast<const arrow::Int64Array&>(*row->column(0)).Value(0) == 0);
    assert(!nulls.Next());
}

void Known(IDbSession* session, IBatchReadable* source) {
    assert(session->ExecuteSql("CREATE TABLE metrics(i INTEGER, r REAL, label TEXT)") >= 0);
    assert(session->ExecuteSql("INSERT INTO metrics VALUES(2.5, NULL, NULL)") >= 0);
    const std::vector<DatabaseResultColumn> aggregates{{0, DatabaseAggregateInput{"metrics", "i", true}, true},
                                                       {1, DatabaseAggregateInput{"metrics", "r", false}, true},
                                                       {2, DatabaseAggregateInput{"metrics", "label", false}, true}};
    for (const char* tail : {" WHERE 0", " WHERE 0 GROUP BY i", ""}) {
        const std::string sql = std::string("SELECT SUM(i), MIN(r), MAX(label) FROM metrics") + tail;
        Calls calls;
        counter = &calls;
        Query q(source, sql.c_str(), aggregates);
        auto schema = q.Schema();
        assert(schema->field(0)->type()->id() == (*tail ? arrow::Type::INT64 : arrow::Type::DOUBLE));
        assert(schema->field(1)->type()->id() == arrow::Type::DOUBLE);
        assert(schema->field(2)->type()->id() == arrow::Type::STRING);
        auto row = q.Next();
        assert(bool(row) == (sql.find("GROUP BY") == sql.npos));
        if (row) {
            assert(row->column(1)->IsNull(0) && row->column(2)->IsNull(0));
            if (*tail)
                assert(row->column(0)->IsNull(0));
            else
                assert(static_cast<const arrow::DoubleArray&>(*row->column(0)).Value(0) == 2.5);
        }
        assert(!q.Next() && calls.runs == 1);
        counter = nullptr;
    }
    Query direct(source, "SELECT i FROM t WHERE 0");
    assert(direct.Schema()->field(0)->type()->id() == arrow::Type::INT64);
    SqliteReaderProbe::Check(direct.reader.get(), 0, 0);
    assert(!direct.Next());
    {
        struct Provider final : IManagedDatasetProvider {
            const char* Producer() const override { return "test.integer"; }
            bool Candidate(const ManagedRelation& r) const override { return r.name == "numbers"; }
            int Inspect(const ManagedRelation& r, const ManagedCatalogQuery&, ManagedDatasetMetadata* out,
                        DataSemanticsError*) const override {
                assert(r.fields.size() == 1 && r.fields[0].name == "x" && r.fields[0].native_type == "TEXT");
                *out = {Producer(),          "number", "data",
                        "/resources/number", "",       arrow::schema({arrow::field("x", arrow::uint64(), false)})};
                return 0;
            }
        } provider;
        auto* loader = PluginLoader::Single();
        loader->Regist(IID_MANAGED_DATASET_PROVIDER, &provider);
        DatabasePlugin plugin;
        assert(plugin.Option("type=sqlite;name=probe;path=:memory:;pool_size=1") == 0);
        assert(plugin.Load(loader) == 0 && plugin.Start() == 0);
        auto db = plugin.AcquireChannel("sqlite", "probe");
        assert(db && db->ExecuteSql("CREATE TABLE numbers(x TEXT)") >= 0);
        assert(db->ExecuteSql("INSERT INTO numbers VALUES ('18446744073709551615')") >= 0);
        Query managed(db.get(), "SELECT x AS n FROM numbers");
        auto field = managed.Schema()->field(0);
        assert(field->name() == "n" && field->type()->id() == arrow::Type::UINT64 && !field->nullable());
        SqliteReaderProbe::Check(managed.reader.get(), 0, 0);
        assert(static_cast<const arrow::UInt64Array&>(*managed.Next()->column(0)).Value(0) == UINT64_MAX);
        assert(!managed.Next());
    }
    PluginLoader::Single()->Unload();
    for (bool empty : {false, true}) {
        Query sum(source,
                  empty ? "SELECT SUM(i),MAX(CASE WHEN i<0 THEN 1 END) FROM t WHERE 0"
                        : "SELECT SUM(i),MAX(CASE WHEN i<0 THEN 1 END) FROM t WHERE i IN(2,3)",
                  {{0, arrow::int64(), true}, {1, arrow::int64(), true}});
        sum.Schema();
        SqliteReaderProbe::Check(sum.reader.get(), 0, 0);
        auto row = sum.Next();
        assert(row->column(1)->IsNull(0) && row->column(0)->IsNull(0) == empty);
        if (!empty) assert(static_cast<const arrow::Int64Array&>(*row->column(0)).Value(0) == 5);
    }
}

void Batches(IBatchReadable* source) {
    for (int size : {1, 2}) {
        Query q(source, "SELECT CASE WHEN i=2 THEN 15.0 END AS x FROM t WHERE i<=2 ORDER BY i");
        SqliteReaderProbe::Configure(q.reader.get(), size);
        auto schema = q.Schema();
        assert(schema->field(0)->type()->id() == arrow::Type::DOUBLE && schema->field(0)->nullable());
        SqliteReaderProbe::Check(q.reader.get(), 2, 8);
        auto first = q.Next();
        assert(first->num_rows() == size && first->column(0)->IsNull(0));
        auto last = size == 1 ? q.Next() : first;
        assert(static_cast<const arrow::DoubleArray&>(*last->column(0)).Value(size - 1) == 15.0);
        assert(!q.Next());
    }
    int64_t peak = 0;
    for (int tail : {100, 1000}) {
        arrow::ProxyMemoryPool pool(arrow::default_memory_pool());
        std::string sql = "SELECT i,CASE WHEN i>=1025 THEN 15.0 END FROM t WHERE i<=" + std::to_string(1025 + tail);
        Query q(source, sql.c_str());
        SqliteReaderProbe::Configure(q.reader.get(), 1024, &pool);
        q.Schema();
        SqliteReaderProbe::Check(q.reader.get(), 1025, 1025 * 8 + 8);
        assert(pool.bytes_allocated() > 0);
        if (peak) assert(pool.max_memory() == peak);
        peak = pool.max_memory();
        int rows = 0;
        while (auto b = q.Next()) rows += b->num_rows();
        assert(rows == 1025 + tail && pool.bytes_allocated() == 0);
        SqliteReaderProbe::Released(q.reader.get());
    }
}
void ProbeLimits(IDbSession* session, IBatchReadable* source) {
    Query(source, "SELECT i,NULL AS missing FROM t WHERE 0").Fail("column 2 (missing): unknown type: empty result");
    Query(source, "SELECT i,NULL AS missing FROM t LIMIT 3").Fail("column 2 (missing): unknown type: all NULL");
    Query exact(source, "SELECT CASE WHEN i=4096 THEN i END AS x FROM t ORDER BY i");
    assert(exact.Schema()->field(0)->type()->id() == arrow::Type::INT64);
    SqliteReaderProbe::Check(exact.reader.get(), 4096, 8);
    int rows = 0;
    while (auto b = exact.Next()) {
        const auto& a = static_cast<const arrow::Int64Array&>(*b->column(0));
        for (int j = 0; j < a.length(); ++j) {
            ++rows;
            assert(rows == 4096 ? !a.IsNull(j) && a.Value(j) == 4096 : a.IsNull(j));
        }
    }
    assert(rows == 5000);
    for (int size : {1, 1024}) {
        Query q(source, "SELECT i,CASE WHEN i=4097 THEN i END AS x FROM t ORDER BY i");
        arrow::ProxyMemoryPool pool(arrow::default_memory_pool());
        SqliteReaderProbe::Configure(q.reader.get(), size, &pool);
        Calls calls;
        counter = &calls;
        q.Fail("column 2 (x): probe limit exceeded");
        counter = nullptr;
        assert(calls.rows == 4096 && calls.types == 8192 && pool.bytes_allocated() == 0);
    }
    assert(session->ExecuteSql("CREATE TABLE wide(payload BLOB)") >= 0);
    assert(session->ExecuteSql("INSERT INTO wide VALUES(zeroblob(4194296)),(zeroblob(4194297)),"
                               "(zeroblob(4194305)),(zeroblob(4194304))") >= 0);
    Query full(source, "SELECT payload,1 AS x FROM wide WHERE rowid=1");
    full.Schema();
    SqliteReaderProbe::Check(full.reader.get(), 1, 4194304);
    assert(static_cast<const arrow::BinaryArray&>(*full.Next()->column(0)).value_length(0) == 4194296);
    assert(!full.Next());
    Query(source, "SELECT payload,1 AS x FROM wide WHERE rowid=2").Fail("column 2 (x): probe limit exceeded");
    Query wide(source, "SELECT payload,1 AS x FROM wide WHERE rowid=3");
    arrow::ProxyMemoryPool pool(arrow::default_memory_pool());
    SqliteReaderProbe::Configure(wide.reader.get(), 1024, &pool);
    wide.Fail("column 1 (payload): probe limit exceeded");
    assert(pool.max_memory() == 0);
    Query(source, "SELECT payload,NULL AS x FROM wide WHERE rowid=4").Fail("column 2 (x): probe limit exceeded");
    Query bytes(source, "SELECT '汉',x'', '', 1.5");
    bytes.Schema();
    SqliteReaderProbe::Check(bytes.reader.get(), 1, 11);
    auto b = bytes.Next();
    assert(b->column(1)->null_count() == 0 && b->column(2)->null_count() == 0 && !bytes.Next());
}

void ReadFailures(IBatchReadable* source) {
    for (int size : {1, 2, 1024}) {
        arrow::ProxyMemoryPool pool(arrow::default_memory_pool());
        Query q(source, "SELECT CASE WHEN i<=1024 THEN i ELSE '001' END AS v FROM t ORDER BY i");
        SqliteReaderProbe::Configure(q.reader.get(), size, &pool);
        Calls calls;
        counter = &calls;
        auto schema = q.Schema();
        for (int i = 0; i < 1024; i += size) assert(q.Next()->schema()->Equals(*schema));
        q.Fail("column 1 (v): storage type conflict", false);
        counter = nullptr;
        assert(calls.rows == 1025 && calls.types == 1025 && pool.bytes_allocated() == 0);
    }
    Query(source, "SELECT 1 AS x,NULL AS y UNION ALL SELECT 1.5,2").Fail("column 1 (x): storage type conflict");
    Query(source, "SELECT NULL AS n", {{0, arrow::int64(), false}}).Fail("column 1 (n): unexpected NULL", false);
    Query(source, "SELECT abs(-9223372036854775808)").Fail("integer overflow");
    Query overflow(source, "SELECT 1 UNION ALL SELECT abs(-9223372036854775808)");
    SqliteReaderProbe::Configure(overflow.reader.get(), 1);
    assert(overflow.Next()->num_rows() == 1);
    overflow.Fail("integer overflow", false);
    Query interrupted(source, "SELECT i,NULL FROM t ORDER BY i");
    SqliteReaderProbe::InterruptProbe(interrupted.reader.get());
    interrupted.Fail("SQLite read cancelled");
    arrow::ProxyMemoryPool pool(arrow::default_memory_pool());
    Query pending(source, "SELECT i,CASE WHEN i>=1025 THEN i END FROM t ORDER BY i");
    SqliteReaderProbe::Configure(pending.reader.get(), 1024, &pool);
    assert(pending.Next()->num_rows() == 1024 && pool.bytes_allocated() > 0);
    pending.reader->Cancel();
    pending.Fail("SQLite read cancelled", false);
    assert(pool.bytes_allocated() == 0);
}
}  // namespace

void TestSqliteResults() {
    SqliteDriver driver;
    assert(driver.Connect({{"path", ":memory:"}}) == 0);
    auto session = driver.CreateSession();
    assert(session->ExecuteSql("CREATE TABLE t(i INTEGER PRIMARY KEY)") >= 0);
    assert(session->ExecuteSql("WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<5000) "
                               "INSERT INTO t SELECT x FROM n") >= 0);
    auto* source = dynamic_cast<IBatchReadable*>(session.get());
    assert(source);
    Expressions(source);
    Bound(source);
    Known(session.get(), source);
    Batches(source);
    ProbeLimits(session.get(), source);
    ReadFailures(source);
}
