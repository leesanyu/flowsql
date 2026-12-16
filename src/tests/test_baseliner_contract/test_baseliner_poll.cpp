// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <operators/baseliner/poll_input.h>
#include <operators/npm_basic/npm_basic_result_consumer.h>
#include <operators/npm_basic/npm_result_progress.h>
#include <operators/npm_basic/output/npm_basic_result_encoder.h>
#include <services/database/database_plugin.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wtype-limits"
#include <common/loader.hpp>
#pragma GCC diagnostic pop
#include <tests/common/test_environment.h>
#include <unistd.h>
#include <cassert>
#include <fstream>
#include <sstream>
#include <thread>

using namespace flowsql;
using namespace flowsql::baseliner;
namespace {
int PublishForRun(flowsql::npm::INpmFamilyProgressConsumer* publisher, const flowsql::npm::NpmResultContext& context,
                  flowsql::npm::NpmFamilyPublicationRequest request) {
    request.key = {"basic_ipv4", "npm_basic_ipv4_history", context.run_id};
    flowsql::npm::NpmFamilyPublishedProgress confirmed;
    return publisher->PublishProgress(request, &confirmed);
}

constexpr int64_t second = 1000000000LL;
void CheckAt(bool ok, const std::string& error, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, error.c_str());
        std::abort();
    }
}
#define Check(ok, error) CheckAt(ok, error, __LINE__)
class Budget final : public npm::INpmTaskBudget {
 public:
    npm::NpmBudgetError Reserve(npm::NpmBudgetCategory, uint64_t) override { return npm::NpmBudgetError::kNone; }
    npm::NpmBudgetError Release(npm::NpmBudgetCategory, uint64_t) override { return npm::NpmBudgetError::kNone; }
    npm::NpmBudgetUsage Usage() const override { return {}; }
};
ConfigSnapshot Config(const std::string& source, const std::string& run, int64_t bucket = 60) {
    ConfigSnapshot c;
    c.config.source = source;
    c.config.task_key = "poll";
    c.config.mode = Mode::kPoll;
    c.config.bucket_seconds = bucket;
    c.config.read.page_rows = 1;
    c.config.read.poll_interval_ms = 1;
    Dataset d;
    d.id = "basic";
    d.table = "npm_basic_ipv4_history";
    d.scope.contract = "npm.basic";
    d.scope.producer_scope = run;
    d.bucket_column = "period_start_ns";
    d.unit = TimeUnit::kNs;
    d.fields = {{"__npm_run_id", LogicalType::kUtf8},     {"session_id", LogicalType::kUInt64},
                {"revision", LogicalType::kUInt64},       {"primary_label_id", LogicalType::kUInt64},
                {"period_start_ns", LogicalType::kInt64}, {"interval_wire_bytes_total", LogicalType::kUInt64}};
    d.series_keys = {"primary_label_id"};
    d.deduplicate_keys = {"__npm_run_id", "session_id", "revision"};
    Metric m;
    m.id = "bytes";
    m.value = {"interval_wire_bytes_total", Aggregate::kSum};
    d.metrics = {m};
    c.config.datasets = {d};
    return c;
}
BlockInputProgress Boundary(PollInput& input, std::vector<double>* values = nullptr) {
    for (int i = 0; i < 100; ++i) {
        auto event = input.PollBlock(10);
        if (event.kind == BlockPollEvent::kTimeout) continue;
        Check(event.kind == BlockPollEvent::kData, input.LastError());
        BlockInputProgress before;
        assert(input.ReadInputProgress(&before) != 0);
        if (event.batch->num_rows() && values) {
            auto array = std::static_pointer_cast<arrow::DoubleArray>(event.batch->GetColumnByName("value"));
            for (int64_t row = 0; row < array->length(); ++row) values->push_back(array->Value(row));
        }
        Check(input.ReleaseBlock(event.batch) == 0, "release");
        BlockInputProgress after;
        Check(input.ReadInputProgress(&after) == 0, "released progress");
        if (!event.batch->num_rows()) return after;
    }
    std::abort();
}
void Test(database::DatabasePlugin& plugin, const std::string& category, const std::string& name) {
    auto source = plugin.AcquireChannel(category.c_str(), name.c_str());
    Check(source && source->IsConnected(), "required source unavailable: " + category);
    const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
    npm::NpmResultContext context{"baseline-t3", "baseliner-t3-" + category + "-" + std::to_string(stamp)};
    auto entity = npm::NpmBasicEntityDescriptor(flowsql::packet::AddressFamily::kIPv4);
    auto entity6 = npm::NpmBasicEntityDescriptor(flowsql::packet::AddressFamily::kIPv6);
    auto factory = npm::MakeNpmDatabaseResultConsumerFactory(source.get(), "netadapter.baseliner-t3");
    std::unique_ptr<npm::INpmManagedResultConsumer> consumer;
    const int created = factory->Create(context, {entity, entity6}, std::make_shared<Budget>(), &consumer);
    Check(created == 0, category + ": " + factory->LastError());
    auto* publisher = dynamic_cast<npm::INpmFamilyProgressConsumer*>(consumer.get());
    assert(publisher);
    auto publish = [&](int64_t closed) {
        npm::NpmFamilyPublicationRequest p;
        p.period_ns = 15 * second;
        p.closed_before_ns = closed * second;
        Check(PublishForRun(publisher, context, p) == 0, "publish");
        p.key = {entity6.entity_id, "npm_basic_ipv6_history", context.run_id};
        npm::NpmFamilyPublishedProgress confirmed;
        Check(publisher->PublishProgress(p, &confirmed) == 0, "publish IPv6 family");
        assert(confirmed.publication.closed_before_ns == p.closed_before_ns && confirmed.epoch == context.run_id);
    };
    auto write = [&](uint64_t revision, int64_t start, uint64_t bytes, bool metadata = false) {
        npm::NpmBasicResult4 row;
        row.session_id = 1;
        row.revision = revision;
        row.primary_label_id = 17;
        row.protocol_status = npm::NpmProtocolStatus::kUnknown;
        row.is_final = metadata;
        if (metadata) row.end_reason = npm::NpmSessionEndReason::kEof;
        row.period = npm::NpmBasicPeriodStats{
            start * second, (start + 15) * second, true, metadata ? uint64_t{0} : uint64_t{1}, 0, bytes, 0, bytes};
        std::shared_ptr<arrow::RecordBatch> batch;
        Check(npm::EncodeNpmBasicResults({row}, &batch, nullptr, true) == npm::NpmBasicEncodeError::kNone, "encode");
        Check(consumer->Consume(context, entity, *batch) == 0, "consume");
    };
    auto c = Config(category + "." + name, context.run_id);
    // Old metadata alone is insufficient even though the run is writing and table exists.
    {
        PollInput old;
        assert(old.Initialize(c, source, c.config.source) != 0);
    }
    publish(0);
    write(1, 0, 3);
    write(2, 15, 7);
    write(3, 30, 9);
    npm::NpmBasicResult6 row6;
    row6.session_id = 1;
    row6.revision = 1;
    row6.primary_label_id = 17;
    row6.protocol_status = npm::NpmProtocolStatus::kUnknown;
    row6.period = npm::NpmBasicPeriodStats{0, 15 * second, true, 1, 0, 77, 0, 77};
    std::shared_ptr<arrow::RecordBatch> batch6;
    Check(npm::EncodeNpmBasicResults(std::vector<npm::NpmBasicResult6>{row6}, &batch6, nullptr, true) ==
              npm::NpmBasicEncodeError::kNone,
          "encode IPv6");
    Check(consumer->Consume(context, entity6, *batch6) == 0, "consume IPv6");
    publish(45);
    {
        auto family6 = Config(category + "." + name, context.run_id);
        family6.config.datasets.front().table = "npm_basic_ipv6_history";
        PollInput empty_family;
        Check(empty_family.Initialize(family6, source, family6.config.source) == 0, empty_family.LastError());
        auto boundary = Boundary(empty_family);
        assert(boundary.datasets.size() == 1 && boundary.datasets.front().closed_before_bucket == 0);
        assert(empty_family.PollBlock(0).kind == BlockPollEvent::kTimeout);
    }
    PollInput input;
    Check(input.Initialize(c, source, c.config.source) == 0, input.LastError());
    auto p2 = Boundary(input);
    assert(p2.datasets.size() == 1 && p2.datasets[0].closed_before_bucket == 0);
    assert(input.PollBlock(0).kind == BlockPollEvent::kTimeout && !input.IsFinished());
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    write(4, 45, 11);
    publish(60);
    {
        auto family6 = c;
        family6.config.datasets.front().table = "npm_basic_ipv6_history";
        PollInput v6;
        Check(v6.Initialize(family6, source, c.config.source) == 0, v6.LastError());
        std::vector<double> totals;
        const auto selected = Boundary(v6, &totals);
        assert(totals == std::vector<double>{77} && selected.datasets.at(0).committed_position == "3");
        PollInput restarted;
        Check(restarted.Initialize(family6, source, c.config.source, selected, v6.Cursors()) == 0,
              restarted.LastError());
    }
    auto batch = input.PollBlock(0);
    Check(batch.kind == BlockPollEvent::kData && batch.batch->num_rows() == 1, input.LastError());
    assert(std::static_pointer_cast<arrow::DoubleArray>(batch.batch->GetColumnByName("value"))->Value(0) == 30);
    assert(std::static_pointer_cast<arrow::StringArray>(batch.batch->GetColumnByName("source_epoch"))->GetString(0) ==
           context.run_id);
    // Advance the writer while a frozen range is held by the reader; only position 3 may be confirmed.
    write(5, 60, 30);
    publish(90);
    Check(input.ReleaseBlock(batch.batch) == 0, "release data");
    auto p3 = Boundary(input);
    const auto at3 = input.Cursors();
    assert(p3.datasets[0].committed_position == "3" && p3.datasets[0].closed_before_bucket == 1);
    PollInput resumed;
    Check(resumed.Initialize(c, source, c.config.source, p3, at3) == 0, resumed.LastError());
    auto p4 = Boundary(resumed);
    assert(p4.datasets[0].committed_position == "4" && p4.datasets[0].closed_before_bucket == 1);
    write(6, 90, 40);
    publish(120);
    std::vector<double> values;
    auto p5 = Boundary(resumed, &values);
    assert(values == std::vector<double>{70} && p5.datasets[0].closed_before_bucket == 2);
    {
        auto limited = c;
        limited.config.datasets[0].scope.begin_bucket = 0;
        limited.config.datasets[0].scope.end_bucket = 1;
        PollInput clipped;
        Check(clipped.Initialize(limited, source, c.config.source) == 0, clipped.LastError());
        std::vector<double> only;
        auto boundary = Boundary(clipped, &only);
        assert(only == std::vector<double>{30} && boundary.datasets[0].closed_before_bucket == 1);
        PollInput again;
        Check(again.Initialize(limited, source, c.config.source, boundary, clipped.Cursors()) == 0, again.LastError());
        assert(again.PollBlock(0).kind == BlockPollEvent::kTimeout);
        PollInput unbound;
        assert(unbound.Initialize(limited, source, c.config.source, boundary) != 0);
    }
    {
        PollInput stopped;
        Check(stopped.Initialize(c, source, c.config.source, p3, at3) == 0, stopped.LastError());
        auto data = stopped.PollBlock();
        assert(data.kind == BlockPollEvent::kData && data.batch->num_rows());
        assert(stopped.ReleaseBlock(data.batch) == 0);
        auto edge = stopped.PollBlock();
        assert(edge.kind == BlockPollEvent::kData && !edge.batch->num_rows());
        stopped.Cancel();
        assert(stopped.ReleaseBlock(edge.batch) == 0);
        BlockInputProgress held;
        assert(stopped.ReadInputProgress(&held) == 0 && held.datasets.at(0).committed_position == "3");
    }
    write(7, 0, 0, true);  // zero-increment terminal metadata never reopens bucket 0
    publish(180);
    values.clear();
    auto p6 = Boundary(resumed, &values);
    const auto at6 = resumed.Cursors();
    assert(values.empty() && p6.datasets[0].closed_before_bucket == 3);
    // Same source at m=1 emits the original six nonempty period buckets; pagination does not change observations.
    auto aligned = Config(c.config.source, context.run_id, 15);
    aligned.config.read.page_rows = 3;
    {
        PollInput one;
        Check(one.Initialize(aligned, source, c.config.source) == 0, one.LastError());
        Boundary(one, &values);
        assert(values == std::vector<double>({3, 7, 9, 11, 30, 40}));
    }
    {
        auto bad = c;
        bad.config.bucket_seconds = 44;
        PollInput p;
        assert(p.Initialize(bad, source, c.config.source) != 0);
    }
    {
        auto bad = p3;
        bad.datasets[0].epoch = "other";
        PollInput p;
        assert(p.Initialize(c, source, c.config.source, bad, at3) != 0);
    }
    {
        auto bad = p3;
        bad.datasets[0].committed_position = "999999";
        PollInput p;
        assert(p.Initialize(c, source, c.config.source, bad, at3) != 0);
    }
    {
        auto bad = p3;
        bad.datasets[0].closed_before_bucket = 2;
        PollInput p;
        assert(p.Initialize(c, source, c.config.source, bad, at3) != 0);
    }
    {
        auto small = c;
        small.config.read.max_pending_bytes = 128;
        PollInput p;
        const int rc = p.Initialize(small, source, c.config.source);
        assert(rc != 0 || p.PollBlock(0).kind == BlockPollEvent::kError);
    }
    {
        auto slow = c;
        slow.config.read.poll_interval_ms = 60000;
        PollInput p;
        Check(p.Initialize(slow, source, c.config.source, p6, at6) == 0, p.LastError());
        assert(p.PollBlock(0).kind == BlockPollEvent::kTimeout);
        auto begin = std::chrono::steady_clock::now();
        std::thread waiter([&] { assert(p.PollBlock(5000).kind == BlockPollEvent::kCancelled); });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        p.Cancel();
        waiter.join();
        assert(std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));
    }
    {
        auto bad = c;
        bad.config.datasets[0].scope.producer_scope += "-absent";
        PollInput missing;
        assert(missing.Initialize(bad, source, c.config.source) != 0);
        bad = c;
        bad.config.datasets[0].deduplicate_keys.pop_back();
        PollInput no_revision;
        assert(no_revision.Initialize(bad, source, c.config.source) != 0);
        bad = c;
        bad.config.datasets[0].metrics[0].value.column = "wire_bytes_total";
        PollInput cumulative;
        assert(cumulative.Initialize(bad, source, c.config.source) != 0);
    }
    Check(consumer->Finish() == 0, "finish");
    if (category == "sqlite") {
        const auto where = " WHERE __npm_run_id='" + context.run_id + "' AND revision='1'";
        auto sql = [&](const std::string& statement) {
            Check(source->ExecuteSql(statement.c_str()) >= 0, source->GetLastError());
        };
        for (const auto& invalid :
             {"period_end_ns=30000000000", "period_start_ns=1", "period_complete=0", "revision='0'"}) {
            sql("UPDATE npm_basic_ipv4_data SET " + std::string(invalid) + where);
            PollInput corrupt;
            Check(corrupt.Initialize(c, source, c.config.source) == 0, corrupt.LastError());
            assert(corrupt.PollBlock(0).kind == BlockPollEvent::kError);
            BlockInputProgress unconfirmed;
            assert(corrupt.ReadInputProgress(&unconfirmed) != 0);
            corrupt.Close();
            sql("UPDATE npm_basic_ipv4_data SET "
                "period_start_ns=0,period_end_ns=15000000000,period_complete=1,revision='1' WHERE __npm_run_id='" +
                context.run_id + "' AND revision IN ('0','1')");
        }
        auto update = [&](const std::string& values) {
            sql("UPDATE npm_result_runs SET " + values + " WHERE run_id='" + context.run_id + "'");
        };
        for (const auto& invalid : {"status='purging'", "metadata_status='unknown'"}) {
            update(invalid);
            PollInput rejected;
            assert(rejected.Initialize(c, source, c.config.source, p6, at6) != 0);
            update("status='completed',metadata_status='known'");
        }
        sql("UPDATE npm_result_entities SET revision_column='other' WHERE entity_id='basic_ipv4'");
        PollInput wrong_entity;
        assert(wrong_entity.Initialize(c, source, c.config.source) != 0);
        sql("UPDATE npm_result_entities SET revision_column='revision' WHERE entity_id='basic_ipv4'");
        const auto selected = " WHERE run_id='" + context.run_id + "' AND entity_id='basic_ipv4' AND position=3";
        sql("UPDATE npm_result_progress SET epoch='changed'" + selected);
        PollInput changed;
        assert(changed.Initialize(c, source, c.config.source, p3, at3) != 0);
        sql("UPDATE npm_result_progress SET epoch='" + context.run_id + "'" + selected);
        PollInput valid;
        Check(valid.Initialize(c, source, c.config.source, p3, at3) == 0, valid.LastError());
        sql("DELETE FROM npm_result_progress WHERE run_id='" + context.run_id +
            "' AND entity_id='basic_ipv4' AND position=3");
        PollInput reclaimed;
        assert(reclaimed.Initialize(c, source, c.config.source, p3, at3) != 0);
    }
    const std::string expire = category == "clickhouse"
                                   ? "ALTER TABLE npm_result_runs UPDATE expires_at_ns=1 WHERE run_id='"
                                   : "UPDATE npm_result_runs SET expires_at_ns=1 WHERE run_id='";
    Check(
        source->ExecuteSql(
            (expire + context.run_id + "'" + (category == "clickhouse" ? " SETTINGS mutations_sync=2" : "")).c_str()) >=
            0,
        source->GetLastError());
    {
        PollInput expired;
        assert(expired.Initialize(c, source, c.config.source, p6, at6) != 0);
    }
    assert(input.PollBlock(0).kind == BlockPollEvent::kError);  // never acknowledge the frozen obsolete source
    std::printf("PASS published/poll source: %s\n", category.c_str());
}
}  // namespace
int main() {
    std::istringstream options(flowsql::test::BaselinerOptions());
    std::string isolated_options, connection;
    const auto registry = flowsql::test::WorkspacePath("managed.sqlite");
    while (std::getline(options, connection, '|')) {
        if (!isolated_options.empty()) isolated_options += '|';
        isolated_options += connection + ";managed_registry=" + registry;
    }
    const auto sqlite = isolated_options.find("type=sqlite");
    const auto path_field = isolated_options.find("path=", sqlite);
    Check(sqlite != std::string::npos && path_field != std::string::npos, "sqlite test path required");
    const auto path_end = isolated_options.find_first_of(";|\n", path_field);
    isolated_options.replace(path_field, path_end - path_field,
                             "path=" + flowsql::test::WorkspacePath("poll-") +
                                 std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + ".db");
    auto* loader = flowsql::PluginLoader::Single();
    const char* libraries[] = {NPM_METADATA_PATH};
    Check(!loader->Load(libraries, 1) && !loader->StartAll(), "load metadata provider");
    struct Owner {
        ~Owner() { flowsql::PluginLoader::Single()->Unload(); }
    } owner;
    database::DatabasePlugin plugin;
    const int saved = dup(STDOUT_FILENO);
    FILE* quiet = std::fopen("/dev/null", "w");
    dup2(fileno(quiet), STDOUT_FILENO);
    int rc = plugin.Option(isolated_options.c_str());
    std::fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    std::fclose(quiet);
    Check(rc == 0 && plugin.Load(loader) == 0 && plugin.Start() == 0, "database initialization");

    Test(plugin, "sqlite", "t2sqlite");
    Test(plugin, "mysql", "t2mysql");
    Test(plugin, "postgres", "t2postgres");
    Test(plugin, "clickhouse", "t2clickhouse");
    plugin.Stop();
    plugin.Unload();
}
