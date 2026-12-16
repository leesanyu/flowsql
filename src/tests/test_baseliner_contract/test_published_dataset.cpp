// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <operators/baseliner/poll_input.h>
#include <services/database/database_plugin.h>
#include <tests/common/test_environment.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wtype-limits"
#include <common/loader.hpp>
#pragma GCC diagnostic pop
#include <cassert>
#include <iostream>

using namespace flowsql;
using namespace flowsql::baseliner;
namespace {
void Check(bool ok, const std::string& error) {
    if (!ok) {
        std::cerr << error << std::endl;
        std::abort();
    }
}
struct Host {
    struct Owner {
        ~Owner() { PluginLoader::Single()->Unload(); }
    } owner;
    database::DatabasePlugin plugin;
    std::shared_ptr<IDatabaseChannel> source;
    explicit Host(const std::string& instance = "original", const char* identity = "sales") {
        auto* loader = PluginLoader::Single();
        const char* libraries[] = {PUBLISHED_FIXTURE_PATH};
        const char* options[] = {identity};
        Check(loader->Load(".", libraries, options, 1) == 0 && loader->StartAll() == 0, "load publisher");
        auto option =
            "type=sqlite;name=fixture;path=" + test::WorkspacePath("sales.db") + ";dataset_instance_id=" + instance;
        Check(plugin.Option(option.c_str()) == 0 && plugin.Load(loader) == 0 && plugin.Start() == 0, "database");
        source = plugin.AcquireChannel("sqlite", "fixture");
        assert(source);
    }
    void Sql(const std::string& sql) {
        if (source->ExecuteSql(sql.c_str()) < 0) Check(false, sql + " " + source->GetLastError());
    }
    ~Host() {
        source.reset();
        plugin.Stop();
        plugin.Unload();
    }
};
ConfigSnapshot Config() {
    ConfigSnapshot result;
    auto parsed = ParseConfig(R"({"schema_version":1,"task_key":"sales","source":"sqlite.fixture","mode":"poll",
    "clock":{"bucket_seconds":60,"timezone":"UTC"},"calendar":{"calendar_id":"cn-holiday","calendar_version":"2026.1"},
    "read_policy":{"page_rows":1,"poll_interval_ms":1},
    "datasets":[{"id":"first","table":"sales","fields":{"bucket":"int64","id":"uint64","value":"float64"},
    "scope":{"contract":"fixture","producer_scope":"A"},"series_keys":["id"],
    "deduplicate":{"keys":["id"],"on_duplicate":"require_equal"},"bucket":{"column":"bucket","unit":"bucket_id"},
    "metrics":[{"id":"amount","kind":"value","column":"value","aggregate":"sum","feature_type":"value_basic","profile":"default"}]}]})",
                              &result);
    Check(parsed.ok(), parsed.message);
    return result;
}
BlockInputProgress Read(PollInput& reader, std::vector<double> expected) {
    std::vector<double> actual;
    for (int i = 0; i < 20; ++i) {
        auto event = reader.PollBlock(5);
        Check(event.kind == BlockPollEvent::kData, reader.LastError());
        BlockInputProgress progress;
        assert(reader.ReadInputProgress(&progress) != 0);
        auto values = std::static_pointer_cast<arrow::DoubleArray>(event.batch->GetColumnByName("value"));
        for (int64_t r = 0; r < values->length(); ++r) actual.push_back(values->Value(r));
        assert(reader.ReleaseBlock(event.batch) == 0 && reader.ReadInputProgress(&progress) == 0);
        if (!event.batch->num_rows()) {
            assert(actual == expected);
            return progress;
        }
    }
    std::abort();
}
struct Saved {
    BlockInputProgress progress;
    PollCursors cursors;
};
void RejectBinding(Host& host, const ConfigSnapshot& config, const Saved& saved) {
    PollInput reader;
    assert(reader.Initialize(config, host.source, config.config.source, saved.progress, saved.cursors) != 0);
    Check(reader.LastError().find("changed") != std::string::npos, reader.LastError());
}
Saved Exercise(Host& host) {
    host.Sql("CREATE TABLE sales(bucket INTEGER,id TEXT,value REAL,part TEXT,origin TEXT)");
    host.Sql(
        "INSERT INTO sales "
        "VALUES(0,'1',9,'A','A'),(0,'1',9,'A','A'),(0,'2',11,'A','A'),(1,'1',13,'A','A'),(0,'1',900,'B','B')");
    host.Sql("CREATE TABLE sales_published(stamp INTEGER,part TEXT,epoch TEXT,lo INTEGER,hi INTEGER)");
    host.Sql("INSERT INTO sales_published VALUES(1,'A','same',0,2)");
    auto base = Config();
    auto multi = base;
    auto second = base.config.datasets[0];
    second.id = "second";
    second.filter = {{"id", "eq", uint64_t{1}}};
    multi.config.datasets.push_back(second);
    PollInput reader;
    Check(reader.Initialize(multi, host.source, base.config.source) == 0, reader.LastError());
    assert(Read(reader, {9, 11, 13}).datasets.size() == 1);
    assert(Read(reader, {9, 13}).datasets.size() == 2);
    assert(reader.PollBlock(0).kind == BlockPollEvent::kTimeout);
    reader.Close();
    auto fail = [&](ConfigSnapshot config, const std::string& message) {
        PollInput input;
        if (input.Initialize(config, host.source, base.config.source) == 0) {
            assert(input.PollBlock().kind == BlockPollEvent::kError);
            BlockInputProgress progress;
            assert(input.ReadInputProgress(&progress) != 0);
        }
        Check(input.LastError().find(message) != std::string::npos, input.LastError());
    };
    for (auto contract : {"missing", "ambiguous"}) {
        auto bad = base;
        bad.config.datasets[0].table = "absent";
        bad.config.datasets[0].scope.contract = contract;
        fail(bad, contract);
    }
    auto other = base;
    other.config.datasets[0].scope.producer_scope = "B";
    fail(other, "record");
    auto narrowed = base;
    narrowed.config.datasets[0].fields["part"] = LogicalType::kUtf8;
    narrowed.config.datasets[0].filter = {{"part", "eq", std::string("B")}};
    PollInput empty;
    Check(empty.Initialize(narrowed, host.source, base.config.source) == 0, empty.LastError());
    assert(Read(empty, {}).datasets.size() == 1);
    for (auto test : {base, narrowed}) {
        test.config.datasets[0].scope.contract = "revoke";
        fail(test, "revoked");
    }
    auto bad = base;
    bad.config.datasets[0].scope.contract = "unsupported";
    fail(bad, "constraint");
    host.Sql("INSERT INTO sales VALUES(0,'1',99,'A','A')");
    fail(base, "conflicting");
    host.Sql("DELETE FROM sales WHERE value=99");
    host.Sql("UPDATE sales SET origin='B' WHERE value=11");
    fail(base, "outside");
    host.Sql("UPDATE sales SET origin='A' WHERE value=11");
    PollInput first;
    Check(first.Initialize(base, host.source, base.config.source) == 0, first.LastError());
    Saved saved{Read(first, {9, 11, 13}), first.Cursors()};
    first.Close();
    host.Sql("INSERT INTO sales_published VALUES(1,'B','same',0,2)");
    host.Sql("CREATE TABLE other AS SELECT * FROM sales");
    host.Sql("CREATE TABLE other_published AS SELECT * FROM sales_published");
    RejectBinding(host, other, saved);
    for (int i = 0; i < 3; ++i) {
        auto changed = base;
        if (i == 0) changed.config.datasets[0].table = "other";
        if (i == 1) changed.config.datasets[0].scope.contract = "alias";
        if (i == 2) changed.config.bucket_seconds = 120;
        RejectBinding(host, changed, saved);
    }
    PollInput restore;
    Check(restore.Initialize(base, host.source, base.config.source, saved.progress, saved.cursors) == 0,
          restore.LastError());
    assert(restore.PollBlock(0).kind == BlockPollEvent::kTimeout);
    restore.Close();
    host.Sql("INSERT INTO sales VALUES(2,'1',19,'A','A')");
    host.Sql("INSERT INTO sales_published VALUES(2,'A','same',0,3)");
    PollInput next;
    Check(next.Initialize(base, host.source, base.config.source, saved.progress, saved.cursors) == 0, next.LastError());
    assert(Read(next, {19}).datasets.at(0).closed_before_bucket == 3);
    next.Close();
    host.Sql("DELETE FROM sales_published WHERE stamp=2");
    host.Sql("CREATE TABLE partial AS SELECT bucket,id,value,part FROM sales");
    host.Sql("CREATE TABLE partial_published AS SELECT * FROM sales_published");
    auto missing = base;
    missing.config.datasets[0].table = "partial";
    fail(missing, "origin");
    return saved;
}
}  // namespace
int main() {
    Saved saved;
    {
        Host host;
        saved = Exercise(host);
    }
    {
        Host host("other");
        RejectBinding(host, Config(), saved);
    }
    {
        Host host("original", "replacement");
        RejectBinding(host, Config(), saved);
    }
    std::cout << "PASS independent publisher and exact binding recovery" << std::endl;
}
