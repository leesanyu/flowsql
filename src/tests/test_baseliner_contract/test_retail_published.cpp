// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/api.h>
#include <framework/interfaces/iblock_transform_operator.h>
#include <framework/interfaces/idatabase_factory.h>
#include <operators/baseliner/durable_store.h>
#include <operators/baseliner/poll_input.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <tests/common/test_environment.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wtype-limits"
#include <common/loader.hpp>
#pragma GCC diagnostic pop
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <cassert>
#include <ctime>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>
extern char** environ;

using namespace flowsql;
using namespace flowsql::baseliner;
namespace {
void Check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
struct Runtime {
    PluginLoader* loader = PluginLoader::Single();
    std::shared_ptr<IDatabaseChannel> source, target, oracle;
    explicit Runtime(const std::string& identity = "retail.settled", const std::string& target_role = "target",
                     const std::string& instance = "retail-metrics-test", bool include_oracle = false) {
        auto options = test::DatabaseOptions("postgres", "retail", "source") + ";dataset_instance_id=" + instance +
                       "|" + test::DatabaseOptions("postgres", "output", target_role);
        if (include_oracle) options += "|" + test::DatabaseOptions("postgres", "oracle", "production");
        const char* libraries[] = {RETAIL_PLUGIN_PATH, DATABASE_PLUGIN_PATH, BASELINE_PLUGIN_PATH,
                                   BASELINER_PLUGIN_PATH};
        const char* settings[] = {identity.c_str(), options.c_str(), nullptr, nullptr};
        // Database Option prints its argument. Never send credentials to test logs.
        fflush(stdout);
        const int saved = dup(STDOUT_FILENO);
        FILE* quiet = fopen("/dev/null", "w");
        Check(saved >= 0 && quiet, "suppress private database options");
        dup2(fileno(quiet), STDOUT_FILENO);
        const int loaded = loader->Load(".", libraries, settings, 4);
        fflush(stdout);
        dup2(saved, STDOUT_FILENO);
        close(saved);
        fclose(quiet);
        Check(loaded == 0 && loader->StartAll() == 0, "load retail/database/baseline plugins");
        auto* leases = static_cast<IDatabaseChannelLeaseProvider*>(loader->First(IID_DATABASE_CHANNEL_LEASE_PROVIDER));
        source = leases->AcquireChannel("postgres", "retail");
        target = leases->AcquireChannel("postgres", "output");
        if (include_oracle) {
            oracle = leases->AcquireChannel("postgres", "oracle");
            Check(oracle && oracle->IsConnected(), "oracle channel");
        }
        Check(source && source->IsConnected() && target && target->IsConnected(),
              "required PostgreSQL channels unavailable");
    }
    ~Runtime() {
        oracle.reset();
        target.reset();
        source.reset();
        loader->StopAll();
        loader->Unload();
    }
    void Sql(const std::string& sql) {
        const int rc = source->ExecuteSql(sql.c_str());
        Check(rc >= 0, source->GetLastError());
    }
};
ConfigSnapshot Configuration(const std::string& scope) {
    std::ifstream sample(std::filesystem::path(RETAIL_SQL_PATH).parent_path() / "baseliner.example.json");
    std::ostringstream text;
    text << sample.rdbuf();
    Check(sample.good() || sample.eof(), "read shipped retail config");
    rapidjson::Document doc;
    doc.Parse(text.str().c_str());
    Check(!doc.HasParseError(), "parse shipped retail config");
    doc["task_key"].SetString(scope.c_str(), doc.GetAllocator());
    doc["datasets"][0]["scope"]["producer_scope"].SetString(scope.c_str(), doc.GetAllocator());
    doc["read_policy"]["page_rows"].SetInt(3);
    doc["read_policy"]["poll_interval_ms"].SetInt(1);
    doc["persistence"]["checkpoint_interval_ms"].SetInt(3600000);
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    doc.Accept(writer);
    ConfigSnapshot result;
    auto status = ParseConfig(buffer.GetString(), &result);
    Check(status.ok(), status.message);
    return result;
}
void Seed(Runtime& host, const std::string& scope, int buckets = 42, int stores = 2) {
    host.Sql("INSERT INTO retail_metric_scopes VALUES('" + scope + "','retail-epoch',60000000000,0,0,0)");
    host.Sql("INSERT INTO retail_sales_facts SELECT '" + scope +
             "',t,s,k,CASE WHEN k=1 THEN 60+s+(t%3) ELSE 40 END "
             "FROM generate_series(0," +
             std::to_string(buckets - 1) + ") t CROSS JOIN generate_series(1," + std::to_string(stores) +
             ") s "
             "CROSS JOIN generate_series(1,2) k");
    host.Sql("INSERT INTO retail_metric_buckets SELECT '" + scope + "',t," + std::to_string(stores * 2) +
             ",'complete' "
             "FROM generate_series(0," +
             std::to_string(buckets - 1) + ") t");
}
void Publish(Runtime& host, const std::string& scope, int position, int end) {
    host.Sql("DO $retail$ BEGIN PERFORM retail_publish('" + scope + "'," + std::to_string(position) + "," +
             std::to_string(end) + "); END $retail$");
}
struct ReadResult {
    BlockInputProgress progress;
    PollCursors cursors;
    std::vector<double> values;
};
ReadResult Read(PollInput& input) {
    ReadResult result;
    for (int i = 0; i < 10000; ++i) {
        auto event = input.PollBlock(5);
        Check(event.kind == BlockPollEvent::kData, input.LastError());
        auto values = std::static_pointer_cast<arrow::DoubleArray>(event.batch->GetColumnByName("value"));
        for (int64_t r = 0; r < values->length(); ++r) result.values.push_back(values->Value(r));
        Check(input.ReleaseBlock(event.batch) == 0, "release poll batch");
        Check(input.ReadInputProgress(&result.progress) == 0, "read poll boundary");
        if (!event.batch->num_rows()) {
            result.cursors = input.Cursors();
            return result;
        }
    }
    throw std::runtime_error("retail poll did not reach a publication boundary");
}
void Install(Runtime& host) {
    std::ifstream file(RETAIL_SQL_PATH);
    std::ostringstream text;
    text << file.rdbuf();
    Check(file.good() || file.eof(), "read producer SQL");
    host.Sql(text.str());
}
void Contract(Runtime& host, const std::string& scope) {
    Install(host);
    Seed(host, scope);
    Seed(host, scope + "b");
    host.Sql("UPDATE retail_sales_facts SET amount=450 WHERE scope_id='" + scope + "b'");
    Publish(host, scope, 1, 40);
    auto config = Configuration(scope);
    PollInput input;
    Check(input.Initialize(config, host.source, config.config.source) == 0, input.LastError());
    auto first = Read(input);
    Check(first.values.size() == 80, "exactly two series in forty closed buckets");
    for (size_t i = 0; i < first.values.size(); ++i)
        Check(first.values[i] == 101 + (i / 2) % 3 + i % 2, "retail value excludes other settlement");
    Check(first.progress.datasets.at(0).closed_before_bucket == 40, "bucket 40 remains unpublished");
    Check(input.PollBlock(0).kind == BlockPollEvent::kTimeout, "duplicate poll has no observations");
    input.Close();
    Publish(host, scope + "b", 1, 42);
    PollInput exact;
    Check(exact.Initialize(config, host.source, config.config.source, first.progress, first.cursors) == 0,
          exact.LastError());
    Check(exact.PollBlock(0).kind == BlockPollEvent::kTimeout,
          "other settlement publication cannot change original position");
    exact.Close();
    PollInput reread;
    Check(reread.Initialize(config, host.source, config.config.source) == 0, reread.LastError());
    const auto repeated = Read(reread);
    Check(repeated.values == first.values && repeated.progress.datasets.at(0).committed_position == "settlement/1",
          "rereading original prefix after other settlement publishes gives identical values and exact position");
    reread.Close();
    Check(host.source->ExecuteSql(
              ("UPDATE retail_sales_facts SET amount=900 WHERE scope_id='" + scope + "' AND bucket=0").c_str()) < 0,
          "producer forbids mutation of closed facts");
    host.Sql("UPDATE retail_metric_buckets SET status='pending' WHERE scope_id='" + scope + "' AND bucket=40");
    Check(host.source->ExecuteSql(
              ("DO $retail$ BEGIN PERFORM retail_publish('" + scope + "',2,42); END $retail$").c_str()) < 0,
          "incomplete bucket prevents publication");
    host.Sql("UPDATE retail_metric_buckets SET status='complete' WHERE scope_id='" + scope + "' AND bucket=40");
    Publish(host, scope, 2, 42);
    PollInput next;
    Check(next.Initialize(config, host.source, config.config.source, first.progress, first.cursors) == 0,
          next.LastError());
    auto second = Read(next);
    Check(second.values == std::vector<double>({102, 103, 103, 104}), "only new buckets 40 and 41");
    next.Close();
    for (int fault = 0; fault < 4; ++fault) {
        auto wrong = config;
        if (fault == 0) wrong.config.datasets[0].scope.producer_scope = scope + "b";
        if (fault == 1) wrong.config.bucket_seconds = 120;
        if (fault == 2) host.Sql("UPDATE retail_metric_scopes SET first_bucket=41 WHERE scope_id='" + scope + "'");
        if (fault == 3)
            host.Sql("UPDATE retail_metric_publications SET status='revoked' WHERE scope_id='" + scope +
                     "' AND position=1");
        PollInput rejected;
        Check(rejected.Initialize(wrong, host.source, wrong.config.source, first.progress, first.cursors) != 0,
              "changed binding or expired position rejected before reading");
        if (fault == 2) host.Sql("UPDATE retail_metric_scopes SET first_bucket=0 WHERE scope_id='" + scope + "'");
    }
}
std::string With(const std::string& json) {
    rapidjson::Document doc(rapidjson::kObjectType);
    doc.AddMember("parameters", rapidjson::Value(json.c_str(), doc.GetAllocator()), doc.GetAllocator());
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    doc.Accept(writer);
    return buffer.GetString();
}
std::shared_ptr<arrow::RecordBatch> Query(IDatabaseChannel& channel, const std::string& sql) {
    std::shared_ptr<IDatabaseAtomicSession> session;
    auto status = dynamic_cast<IDatabaseAtomicTarget&>(channel).AcquireAtomicSession({}, &session);
    Check(status.ok(), status.message);
    status = session->Begin();
    Check(status.ok(), status.message);
    std::shared_ptr<arrow::RecordBatch> rows;
    status = ReadAtomicBatch(*session, sql, {}, &rows);
    Check(status.ok(), status.message);
    auto committed = session->Commit();
    Check(committed.status.ok(), committed.status.message);
    session->Close();
    return rows;
}
struct Session {
    IBlockTransformOperator* provider;
    std::unique_ptr<IBlockTransformTask, std::function<void(IBlockTransformTask*)>> task;
    IBlockTransformDatabaseInputTask* input_provider = nullptr;
    IBlockStreamChannel* input = nullptr;
    int64_t boundary = 0;
    uint64_t observations = 0;
    Session(Runtime& host, const ConfigSnapshot& config, bool reject = false)
        : provider(static_cast<IBlockTransformOperator*>(host.loader->First(IID_BLOCK_TRANSFORM_OPERATOR))),
          task(nullptr, [this](IBlockTransformTask* p) {
              if (p) provider->ReleaseTask(p);
          }) {
        auto with = With(config.original_json);
        BlockTransformTaskConfig creation;
        creation.task_id = "retail-live";
        creation.with_params_json = with.c_str();
        creation.pushed_filter_plan_json = "{\"version\":1,\"root\":null}";
        IBlockTransformTask* created = nullptr;
        Check(provider && provider->CreateTask(creation, &created) == 0 && created, "create real Baseliner task");
        task.reset(created);
        Check(
            dynamic_cast<IBlockTransformInputSourceTask*>(created)->BindInputSource(config.config.source.c_str()) == 0,
            "bind source");
        BlockTransformManagedSinkBinding sink;
        sink.sink_channel = host.target.get();
        sink.target = "postgres.output";
        sink.category = "postgres";
        sink.name = "output";
        const int bound = dynamic_cast<IBlockTransformManagedSinkTask*>(created)->BindManagedSink(sink);
        if (reject && bound != 0) {
            Check(!task->LastError().empty(), "explicit binding error");
            std::cout << "REJECT: " << task->LastError() << '\n';
            return;
        }
        Check(bound == 0, task->LastError());
        input_provider = dynamic_cast<IBlockTransformDatabaseInputTask*>(created);
        BlockDatabaseInputBinding binding;
        binding.source = host.source;
        binding.exact_source = config.config.source.c_str();
        BlockDatabaseInput result;
        const int opened = input_provider->CreateDatabaseInput(binding, &result);
        if (reject) {
            Check(opened != 0 && !result.input && !task->LastError().empty(),
                  "invalid restore rejected before consumption");
            std::cout << "REJECT: " << task->LastError() << '\n';
            return;
        }
        Check(opened == 0, task->LastError());
        input = result.input;
        std::shared_ptr<arrow::Schema> output;
        Check(task->Open(result.schema, &output) == 0, task->LastError());
    }
    ~Session() {
        if (input) input_provider->ReleaseDatabaseInput(input);
    }
    bool Step() {
        auto event = input->PollBlock(5);
        if (event.kind == BlockPollEvent::kTimeout) return false;
        auto* diagnostics = dynamic_cast<IPublishedInputDiagnostics*>(input);
        Check(event.kind == BlockPollEvent::kData, diagnostics ? diagnostics->LastError() : "poll failed");
        observations += event.batch->num_rows();
        std::vector<BlockTransformOutput> outputs;
        Check(task->ProcessBlock(event.batch, 0, &outputs) == 0, task->LastError());
        Check(outputs.empty(), "managed results go to database");
        Check(input->ReleaseBlock(event.batch) == 0, "release consumed input");
        BlockInputProgress progress;
        Check(dynamic_cast<IBlockStreamInputProgress*>(input)->ReadInputProgress(&progress) == 0, "input progress");
        if (!progress.datasets.empty()) {
            Check(dynamic_cast<IBlockTransformInputProgressTask*>(task.get())->AcceptInputProgress(progress) == 0,
                  task->LastError());
            boundary = progress.datasets.front().closed_before_bucket;
        }
        return true;
    }
    void Until(int64_t closed) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (boundary < closed && std::chrono::steady_clock::now() < deadline) Step();
        Check(boundary == closed, "task reached exact publication boundary");
    }
    void Finish() {
        std::vector<BlockTransformOutput> outputs;
        Check(task->Flush(&outputs) == 0, task->LastError());
    }
};
StoredGeneration Model(Runtime& host, const ConfigSnapshot& config) {
    DurableStore store;
    Check(store.Open(config, host.target.get(), "inspect-retail") == 0, store.LastError());
    StoredGeneration saved;
    Check(store.Load(&saved) == 0, store.LastError());
    store.Close();
    return saved;
}
void Pipeline(Runtime& host, const std::string& scope) {
    Seed(host, scope);
    Publish(host, scope, 1, 40);
    auto config = Configuration(scope);
    {
        Session session(host, config);
        session.Until(40);
        Check(session.observations == 80, "two series at forty buckets");
        auto count = Query(*host.target, "SELECT COUNT(*) FROM baseline_results WHERE task_key='" + scope + "'");
        auto before = count->column(0)->GetScalar(0).ValueOrDie()->ToString();
        Check(!session.Step(), "repeat poll emits no facts");
        Check(Query(*host.target, "SELECT COUNT(*) FROM baseline_results WHERE task_key='" + scope + "'")
                      ->column(0)
                      ->GetScalar(0)
                      .ValueOrDie()
                      ->ToString() == before,
              "repeat poll writes no duplicate results");
        host.Sql("UPDATE retail_metric_buckets SET row_count=5 WHERE scope_id='" + scope + "' AND bucket=40");
        Check(host.source->ExecuteSql(
                  ("DO $retail$ BEGIN PERFORM retail_publish('" + scope + "',2,42); END $retail$").c_str()) < 0,
              "partial bucket cannot advance");
        Check(!session.Step(), "partial publication has no input");
        host.Sql("UPDATE retail_metric_buckets SET row_count=4 WHERE scope_id='" + scope + "' AND bucket=40");
        Publish(host, scope, 2, 42);
        session.Until(42);
        Check(session.observations == 84, "only four new observations after publication");
        session.Finish();
    }
    auto saved = Model(host, config);
    Check(saved.generation > 0 && saved.progress.datasets.at(0).closed_before_bucket == 42 &&
              saved.progress.datasets.at(0).committed_position == "settlement/2",
          "durable source position");
    auto totals = Query(*host.target, "SELECT COUNT(*),SUM(observed) FROM baseline_results WHERE task_key='" + scope +
                                          "' AND result_kind='evaluation'");
    Check(totals->column(0)->GetScalar(0).ValueOrDie()->ToString() == "84", "all evaluations persisted");
    Check(std::stod(totals->column(1)->GetScalar(0).ValueOrDie()->ToString()) == 8610,
          "selected settlement exact observed sum");
}

ConfigSnapshot Adjust(const ConfigSnapshot& config, const std::function<void(rapidjson::Document&)>& change) {
    rapidjson::Document doc;
    doc.Parse(config.original_json.c_str());
    change(doc);
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    doc.Accept(writer);
    ConfigSnapshot result;
    auto status = ParseConfig(buffer.GetString(), &result);
    Check(status.ok(), status.message);
    return result;
}
struct Child {
    pid_t pid = -1;
    explicit Child(std::vector<std::string> arguments) {
        arguments.insert(arguments.begin(), "/proc/self/exe");
        std::vector<char*> argv;
        for (auto& arg : arguments) argv.push_back(arg.data());
        argv.push_back(nullptr);
        Check(posix_spawn(&pid, "/proc/self/exe", nullptr, nullptr, argv.data(), environ) == 0, "spawn retail child");
    }
    void Wait() {
        int status = 0;
        const auto process = pid;
        Check(waitpid(process, &status, 0) == process, "wait retail child");
        pid = -1;
        Check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "retail child validation failed");
    }
    ~Child() {
        if (pid > 0) {
            kill(pid, SIGTERM);
            waitpid(pid, nullptr, 0);
        }
    }
};
void WaitFile(const std::string& path) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!std::filesystem::exists(path) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Check(std::filesystem::exists(path), "continuous child synchronization timed out");
}
std::shared_ptr<arrow::RecordBatch> Results(Runtime& host, const std::string& scope) {
    auto rows =
        Query(*host.target, "SELECT * FROM baseline_results WHERE task_key='" + scope + "' ORDER BY logical_key");
    auto removed = rows->RemoveColumn(rows->schema()->GetFieldIndex("published_generation"));
    Check(removed.ok(), removed.status().ToString());
    return *removed;
}
void Recovery(Runtime& host, const std::string& scope) {
    Install(host);
    Seed(host, scope);
    Seed(host, scope + "other");
    Publish(host, scope + "other", 1, 42);
    Publish(host, scope, 1, 40);
    const auto signal = test::WorkspacePath(scope + "/continue");
    Child continuous({"--continuous", scope, signal});
    WaitFile(signal + ".ready");
    Child({"--first", scope}).Wait();
    auto config = Configuration(scope);
    const auto before = Model(host, config);
    const auto rows_before = Results(host, scope);
    Check(before.progress.datasets.at(0).closed_before_bucket == 40, "first process saved bucket forty");
    Publish(host, scope, 2, 42);
    const auto where = " WHERE scope_id='" + scope + "'";
    struct Fault {
        const char* name;
        std::string apply, repair;
    };
    const std::vector<Fault> faults{
        {"revoked", "UPDATE retail_metric_publications SET status='revoked'" + where + " AND position=1",
         "UPDATE retail_metric_publications SET status='committed'" + where + " AND position=1"},
        {"pending", "UPDATE retail_metric_publications SET status='pending'" + where + " AND position=2",
         "UPDATE retail_metric_publications SET status='committed'" + where + " AND position=2"},
        {"retention", "UPDATE retail_metric_scopes SET first_bucket=41" + where,
         "UPDATE retail_metric_scopes SET first_bucket=0" + where},
        {"epoch", "UPDATE retail_metric_scopes SET epoch='changed'" + where,
         "UPDATE retail_metric_scopes SET epoch='retail-epoch'" + where},
        {"missing", "DELETE FROM retail_metric_publications" + where + " AND position=1",
         "INSERT INTO retail_metric_publications VALUES('" + scope + "',1,'retail-epoch',0,40,'committed')"},
        {"missing-head", "DELETE FROM retail_metric_publications" + where + " AND position=2",
         "INSERT INTO retail_metric_publications VALUES('" + scope + "',2,'retail-epoch',0,42,'committed')"},
        {"width", "", ""},
        {"adapter", "", ""},
        {"scope", "", ""}};
    for (const auto& fault : faults) {
        if (!fault.apply.empty()) host.Sql(fault.apply);
        Child({"--reject", scope, fault.name}).Wait();
        if (!fault.repair.empty()) host.Sql(fault.repair);
        const auto unchanged = Model(host, config);
        Check(unchanged.generation == before.generation && unchanged.checkpoint == before.checkpoint &&
                  unchanged.progress.datasets.at(0).committed_position == "settlement/1" &&
                  Results(host, scope)->Equals(*rows_before),
              "rejection preserves results, model and position");
    }
    Child({"--resume", scope}).Wait();
    std::ofstream(signal).put('1');
    continuous.Wait();
    const auto resumed = Model(host, config);
    const auto resumed_rows = Results(host, scope);
    Check(resumed.progress.datasets.at(0).closed_before_bucket == 42 && resumed_rows->num_rows() > 84,
          "restarted task saved evaluations and forecasts");
    host.target.swap(host.oracle);
    const auto uninterrupted = Model(host, config);
    Check(resumed.checkpoint == uninterrupted.checkpoint,
          "exact model and poll cursor equality across process restart");
    Check(Results(host, scope)->Equals(*resumed_rows),
          "all logical keys, evaluations and forecasts match continuous process");
    host.target.swap(host.oracle);
    std::cout
        << "PASS: cross-process restart equals continuous model/results/position; nine invalid bindings rejected\n";
}

void Cost(Runtime& host, const std::string& scope) {
    using Clock = std::chrono::steady_clock;
    auto elapsed = [](Clock::time_point begin) {
        return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    };
    auto configuration = [](const std::string& scope) {
        return Adjust(Configuration(scope), [](auto& doc) { doc["read_policy"]["page_rows"].SetInt(4096); });
    };
    for (int stores : {100, 1000}) {
        const auto name = scope + "read" + std::to_string(stores);
        Seed(host, name, 42, stores);
        Publish(host, name, 1, 40);
        auto config = configuration(name);
        const auto cpu = std::clock();
        auto begin = Clock::now();
        PollInput input;
        Check(input.Initialize(config, host.source, config.config.source) == 0, input.LastError());
        auto first = Read(input);
        const double initial = elapsed(begin);
        Check(first.values.size() == size_t(40 * stores), "cost initial observation count");
        begin = Clock::now();
        Publish(host, name, 2, 42);
        auto second = Read(input);
        const double incremental = elapsed(begin);
        Check(second.values.size() == size_t(2 * stores), "cost incremental observation count");
        const double cpu_ms = 1000.0 * (std::clock() - cpu) / CLOCKS_PER_SEC;
        std::cout << "COST {\"kind\":\"read\",\"stores\":" << stores << ",\"raw_rows\":" << 84 * stores
                  << ",\"observations\":" << 42 * stores << ",\"initial_ms\":" << initial
                  << ",\"incremental_ms\":" << incremental << ",\"client_cpu_ms\":" << cpu_ms << "}\n";
    }
    const auto name = scope + "managed";
    constexpr int stores = 100;
    Seed(host, name, 42, stores);
    Publish(host, name, 1, 40);
    const auto config = configuration(name);
    auto begin = Clock::now();
    const auto cpu = std::clock();
    double initial, incremental;
    {
        Session session(host, config);
        session.Until(40);
        initial = elapsed(begin);
        Check(session.observations == 40 * stores, "managed cost initial observations");
        begin = Clock::now();
        Publish(host, name, 2, 42);
        session.Until(42);
        incremental = elapsed(begin);
        Check(session.observations == 42 * stores, "managed cost incremental observations");
        session.Finish();
    }
    const double cpu_ms = 1000.0 * (std::clock() - cpu) / CLOCKS_PER_SEC;
    auto saved = Model(host, config);
    Check(saved.progress.datasets.at(0).closed_before_bucket == 42, "cost durable position");
    auto counts = Query(
        *host.target,
        "SELECT result_kind,COUNT(*),COUNT(expected),COUNT(lower),COUNT(upper) FROM baseline_results WHERE task_key='" +
            name + "' GROUP BY result_kind ORDER BY result_kind");
    Check(counts->num_rows() == 2 && counts->column(1)->GetScalar(0).ValueOrDie()->ToString() == "4200",
          "cost persisted evaluations and forecasts");
    Check(counts->column(2)->GetScalar(1).ValueOrDie()->ToString() == "8400" &&
              counts->column(3)->GetScalar(1).ValueOrDie()->ToString() == "8400" &&
              counts->column(4)->GetScalar(1).ValueOrDie()->ToString() == "8400",
          "warm retail forecasts have expected values and intervals");
    struct rusage usage {};
    Check(getrusage(RUSAGE_SELF, &usage) == 0, "process resource usage");
    std::cout << "COST {\"kind\":\"managed\",\"stores\":" << stores << ",\"raw_rows\":" << 84 * stores
              << ",\"observations\":4200,\"initial_ms\":" << initial << ",\"incremental_ms\":" << incremental
              << ",\"client_cpu_ms\":" << cpu_ms << ",\"checkpoint_bytes\":" << saved.checkpoint.size()
              << ",\"forecasts\":" << counts->column(1)->GetScalar(1).ValueOrDie()->ToString()
              << ",\"process_peak_rss_kib\":" << usage.ru_maxrss << "}\n";
}

}  // namespace
int main(int argc, char** argv) {
    try {
        const std::string mode = argc > 1 ? argv[1] : "";
        const std::string fault = argc > 3 ? argv[3] : "";
        Runtime host(mode == "--reject" && fault == "adapter" ? "retail.changed" : "retail.settled",
                     mode == "--continuous" ? "production" : "target", "retail-metrics-test", mode == "--recovery");
        if (mode == "--first" || mode == "--resume" || mode == "--continuous" || mode == "--reject") {
            auto config = Configuration(argv[2]);
            if (mode == "--reject") {
                if (fault == "width")
                    config = Adjust(config, [](auto& d) { d["clock"]["bucket_seconds"].SetInt(120); });
                if (fault == "scope")
                    config = Adjust(config, [&](auto& d) {
                        const auto scope = std::string(argv[2]) + "other";
                        d["datasets"][0]["scope"]["producer_scope"].SetString(scope.c_str(), d.GetAllocator());
                    });
                Session rejected(host, config, true);
                return 0;
            }
            Session session(host, config);
            if (mode == "--first" || mode == "--continuous") {
                session.Until(40);
                Check(session.observations == 80, "first process exact observations");
            }
            if (mode == "--continuous") {
                std::ofstream(fault + ".ready").put('1');
                WaitFile(fault);
            }
            if (mode != "--first") {
                session.Until(42);
                Check(session.observations == (mode == "--resume" ? 4 : 84), "restart consumes new buckets only");
                session.Finish();
            }
            return 0;
        }
        const auto scope = "retail_" + std::to_string(getpid()) + "_" +
                           std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
        if (mode == "--cost") {
            Install(host);
            Cost(host, scope);
        } else if (mode == "--recovery")
            Recovery(host, scope);
        else {
            Contract(host, scope);
            Pipeline(host, scope + "pipeline");
        }
        std::cout << "PASS: PostgreSQL producer, formal adapter, pagination, settlement isolation and exact recovery\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
