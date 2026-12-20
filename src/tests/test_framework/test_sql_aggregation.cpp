// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <arrow/api.h>
#include <framework/core/sql_aggregation.h>
#include <framework/core/sql_parser.h>
#include <framework/interfaces/istream_window.h>

#include <cassert>
#include <cmath>
#include <optional>

using namespace flowsql;

namespace {
using Batch = std::shared_ptr<arrow::RecordBatch>;

template <typename Builder, typename Value>
std::shared_ptr<arrow::Array> Values(std::initializer_list<std::optional<Value>> data) {
    Builder builder;
    for (const auto& x : data) assert((x ? builder.Append(*x) : builder.AppendNull()).ok());
    return builder.Finish().ValueOrDie();
}

AggregateBatch Run(const std::string& sql, const Batch& input, uint64_t budget = 65536, bool cancel = false,
                   bool read_error = false, bool single_batch = false) {
    auto stmt = SqlParser().Parse(sql);
    assert(stmt.error.empty() && stmt.aggregation);
    AggregatePlan plan;
    std::string error;
    if (!BindAggregation(stmt.aggregation, input->schema(), &plan, &error)) return arrow::Status::Invalid(error);
    int64_t i = 0;
    return ComputeAggregation(
        plan,
        [&]() -> AggregateBatch {
            if (single_batch && i < input->num_rows()) {
                i = input->num_rows();
                return input;
            }
            if (i < input->num_rows()) return input->Slice(i++, 1);
            if (read_error) return arrow::Status::IOError("injected read error");
            return Batch{};
        },
        budget, [&] { return cancel && i > 0; });
}

std::string Cell(const Batch& batch, int c, int r = 0) {
    return batch->column(c)->GetScalar(r).ValueOrDie()->ToString();
}

void TestStreamAggregation() {
    const auto schema = arrow::schema(
        {arrow::field("ts", arrow::int64()), arrow::field("app", arrow::utf8()), arrow::field("ms", arrow::int64())});
    auto batch =
        [&](std::initializer_list<std::optional<int64_t>> ts, std::initializer_list<std::optional<std::string>> app,
            std::initializer_list<std::optional<int64_t>> ms, std::initializer_list<std::optional<int32_t>> partition) {
            auto rows = arrow::RecordBatch::Make(
                schema, ts.size(),
                {Values<arrow::Int64Builder, int64_t>(ts), Values<arrow::StringBuilder, std::string>(app),
                 Values<arrow::Int64Builder, int64_t>(ms)});
            return WindowBatch{
                rows, std::static_pointer_cast<arrow::Int32Array>(Values<arrow::Int32Builder, int32_t>(partition))};
        };
    const std::string select =
        "SELECT app, window_start, window_end, window_status, count(*) AS n, count(ms) AS valid_n, sum(ms) AS "
        "total_ms, avg(ms) AS avg_ms FROM ";
    const std::string where = " WHERE ms IS NULL OR ms>=0 GROUP BY app WINDOW TUMBLING(ts UNIT ";
    const std::string width = ", INTERVAL 5 MINUTE)";
    auto bind = [&](int delay = 0, const std::string& unit = "unix_ms") {
        auto stmt = SqlParser().Parse(select + "kafka.requests" + where + unit + width + " WATERMARK DELAY INTERVAL " +
                                      std::to_string(delay) + " SECOND INTO kafka.results");
        AggregatePlan plan;
        std::string error;
        assert(stmt.aggregation && BindAggregation(stmt.aggregation, schema, &plan, &error));
        return plan;
    };
    std::vector<Batch> results;
    auto deliver = [&](const Batch& rows) {
        results.push_back(rows);
        return WindowReceipt{rows->num_rows(), true};
    };
    auto running = [] { return false; };
    const std::vector<int32_t> partitions{0, 1};
    const auto plan = bind();
    auto sample = batch({0, 1000, 2000, 299999, 300000, 300000}, {"a", "a", "b", "a", "a", "a"},
                        {10, 20, std::nullopt, std::nullopt, 7, 5}, {0, 0, 1, 1, 0, 1});
    auto finite = Run(select + "dataframe.requests" + where + "unix_ms" + width, sample.rows).ValueOrDie();
    auto slice = [&](int offset, int count) {
        return WindowBatch{sample.rows->Slice(offset, count),
                           std::static_pointer_cast<arrow::Int32Array>(sample.partitions->Slice(offset, count))};
    };
    StreamAggregation stream(plan, partitions, {}, deliver, running);
    assert(stream.Process(slice(0, 2)).ok());
    assert(!stream.Progress().watermark_ms && stream.Progress().partitions_without_progress == 1);
    StreamAggregation unknown(plan, partitions, {}, deliver, running);
    assert(unknown.RestoreCheckpoint(stream.SerializeCheckpoint()).ok());
    assert(!unknown.Progress().watermark_ms && unknown.Progress().partitions_without_progress == 1);
    assert(stream.Process(slice(2, 3)).ok());
    assert(results.empty() && stream.Progress().watermark_ms == 299999 && stream.Progress().active_groups == 3);
    const auto checkpoint = stream.SerializeCheckpoint();
    std::vector<Batch> restored_results;
    StreamAggregation restored(
        plan, partitions, {},
        [&](const Batch& rows) {
            restored_results.push_back(rows);
            return WindowReceipt{rows->num_rows(), true};
        },
        running);
    assert(restored.RestoreCheckpoint(checkpoint).ok());
    assert(restored.Progress().watermark_ms == stream.Progress().watermark_ms &&
           restored.Progress().active_groups == stream.Progress().active_groups &&
           restored.Progress().partitions_without_progress == stream.Progress().partitions_without_progress);
    assert(restored.Process(slice(5, 1)).ok() && restored.Stop().ok());
    assert(restored_results.size() == 2 && restored_results[0]->num_rows() == 2 &&
           restored_results[1]->num_rows() == 1);
    assert(Cell(restored_results[0], 0) == "a" && Cell(restored_results[0], 4) == "3" &&
           Cell(restored_results[0], 5) == "2" && Cell(restored_results[0], 6) == "30" &&
           Cell(restored_results[0], 7) == "15");
    StreamAggregation incompatible(bind(10), partitions, {}, deliver, running);
    assert(incompatible.RestoreCheckpoint(checkpoint).IsInvalid());
    StreamAggregation mismatch(plan, {0, 2}, {}, deliver, running);
    assert(mismatch.RestoreCheckpoint(checkpoint).IsInvalid());
    assert(restored.RestoreCheckpoint(checkpoint.substr(0, checkpoint.size() / 2)).IsInvalid());
    const std::string binary("a\0b", 3);
    StreamAggregation text(plan, partitions, {}, deliver, running);
    assert(text.Process(batch({0, 1}, {binary, std::nullopt}, {10, std::nullopt}, {0, 1})).ok());
    const auto image = text.SerializeCheckpoint();
    assert(unknown.RestoreCheckpoint(image).ok() && unknown.SerializeCheckpoint() == image);
    auto invalid = image;
    invalid.replace(invalid.find("watermark_ns") + 15, 1, "9");
    assert(unknown.RestoreCheckpoint(invalid).IsInvalid() && unknown.SerializeCheckpoint() == image);
    assert(stream.Process(slice(5, 1)).ok());
    assert(stream.Progress().watermark_ms == 300000 && stream.Progress().closed_rows == 2 &&
           stream.Progress().active_groups == 1);
    assert(results.size() == 1 && results[0]->num_rows() == 2 && stream.Stop().ok());
    assert(results.size() == 2 && stream.Progress().stopped_rows == 1 && !stream.Progress().active_groups &&
           !stream.Progress().state_bytes);
    int offset = 0;
    for (const auto& out : results) {
        assert(out->schema()->Equals(*finite->schema(), true));
        for (int c = 0; c < out->num_columns(); ++c) {
            if (c == 3) {
                for (int i = 0; i < out->num_rows(); ++i) assert(Cell(out, c, i) == (offset ? "stopped" : "watermark"));
            } else
                assert(out->column(c)->Equals(finite->column(c)->Slice(offset, out->num_rows())));
        }
        offset += out->num_rows();
    }
    assert(offset == 3);
    results.clear();
    StreamAggregation delayed(bind(10), partitions, {}, deliver, running);
    assert(delayed.Process(batch({0, 310000, 500000}, {"a", "a", "b"}, {1, 1, -1}, {0, 0, 1})).ok());
    assert(!delayed.Progress().watermark_ms && results.empty());
    assert(delayed.Process(batch({309999, 299900}, {"a", "b"}, {1, 1}, {1, 0})).ok());
    assert(delayed.Progress().watermark_ms == 299999 && results.empty());
    assert(delayed.Process(batch({310000}, {"a"}, {1}, {1})).ok());
    assert(delayed.Progress().closed_rows == 2 && delayed.Progress().watermark_ms == 300000);
    assert(delayed.Process(batch({299999}, {"new"}, {1}, {1})).ToString().find("window_late") != std::string::npos);
    StreamAggregation ordered(plan, {0}, {}, deliver, running);
    assert(!ordered.Process(batch({0, 300000, 0}, {"a", "b", "c"}, {1, 1, 1}, {0, 0, 0})).ok());
    assert(ordered.Progress().closed_rows == 1 && ordered.Progress().active_groups == 1);
    StreamAggregation precise(bind(0, "unix_ns"), {0}, {}, deliver, running);
    assert(precise.Process(batch({-1}, {"a"}, {1}, {0})).ok() && precise.Progress().watermark_ms == -1);
    assert(precise.Process(batch({0, 299999999999}, {"a", "a"}, {1, 2}, {0, 0})).ok());
    assert(precise.Progress().closed_rows == 1 && precise.Progress().watermark_ms == 299999);
    StreamAggregation from_ns(bind(0, "unix_ns"), {0}, {}, deliver, running);
    assert(from_ns.RestoreCheckpoint(precise.SerializeCheckpoint()).ok());
    assert(from_ns.SerializeCheckpoint() == precise.SerializeCheckpoint());
    assert(precise.Process(batch({300000000000}, {"b"}, {1}, {0})).ok() && precise.Progress().closed_rows == 2);
    for (auto limit : {WindowLimits{1, 65536}, WindowLimits{20, 1}}) {
        StreamAggregation bounded(plan, partitions, limit, deliver, running);
        assert(bounded.RestoreCheckpoint(checkpoint).IsCapacityError());
        assert(bounded.Process(sample).IsCapacityError() && !bounded.Progress().closed_rows);
    }
    auto real_schema = schema->SetField(2, arrow::field("ms", arrow::float64())).ValueOrDie();
    AggregatePlan real_plan;
    std::string reason;
    assert(BindAggregation(plan.query, real_schema, &real_plan, &reason));
    auto real_batch = batch({0, 1, 2}, {"a", "a", "a"}, {0, 0, 0}, {0, 0, 0});
    real_batch.rows =
        real_batch.rows->SetColumn(2, real_schema->field(2), Values<arrow::DoubleBuilder, double>({1e20, 0.1, 0.2}))
            .ValueOrDie();
    StreamAggregation real(real_plan, {0}, {}, deliver, running), copy(real_plan, {0}, {}, deliver, running);
    assert(real.Process(real_batch).ok() && copy.RestoreCheckpoint(real.SerializeCheckpoint()).ok());
    assert(real.SerializeCheckpoint() == copy.SerializeCheckpoint());
    assert(real.Process(real_batch).ok() && copy.Process(real_batch).ok());
    assert(real.Stop().ok() && copy.Stop().ok() && results.back()->Equals(*results.at(results.size() - 2)));
    StreamAggregation recycle(plan, {0}, {2, 4096}, deliver, running);
    assert(recycle.Process(batch({0, 300000, 600000, 900000}, {"a", "b", "c", "d"}, {1, 1, 1, 1}, {0, 0, 0, 0})).ok());
    assert(recycle.Progress().closed_rows == 3 && recycle.Progress().active_groups == 1);
    assert(!recycle.Process(batch({900001}, {"a"}, {1}, {1})).ok());
    StreamAggregation partial(plan, partitions, {}, [](const Batch&) { return WindowReceipt{1, false}; }, running);
    assert(!partial.Process(sample).ok());
    assert(partial.Progress().closed_rows == 1 && partial.Progress().active_groups == 2);
    for (const auto& invalid :
         {batch({0}, {"a"}, {1}, {}), batch({0}, {"a"}, {1}, {std::nullopt}), batch({0}, {"a"}, {-1}, {2})}) {
        StreamAggregation unassigned(plan, partitions, {}, deliver, running);
        assert(unassigned.Process(invalid).IsInvalid() && !unassigned.Progress().watermark_ms);
    }
    StreamAggregation cancelled(plan, partitions, {}, deliver, [] { return true; });
    assert(cancelled.Process(sample).IsCancelled() && !cancelled.Progress().active_groups);
}

void TestAggregateRows() {
    const auto ts = Values<arrow::Int64Builder, int64_t>({300000, 1000, 2000, 299999, 0, 300000, 88});
    const auto app = Values<arrow::StringBuilder, std::string>({"a", "a", "b", "a", "a", "a", "ignore"});
    const auto ms = Values<arrow::Int64Builder, int64_t>({7, 20, std::nullopt, std::nullopt, 10, 5, -1});
    const auto schema = arrow::schema(
        {arrow::field("ts", arrow::int64()), arrow::field("app", arrow::utf8()), arrow::field("ms", arrow::int64())});
    const auto batch = arrow::RecordBatch::Make(schema, 7, {ts, app, ms});
    const std::string sql =
        "SELECT app, window_start, window_end, window_status, COUNT(*) AS n, COUNT(ms) AS valid_n, SUM(ms), AVG(ms), "
        "min(ms), max(ms) FROM dataframe.r WHERE ms IS NULL OR ms>=0 GROUP BY app WINDOW TUMBLING(ts UNIT unix_ms, "
        "INTERVAL 5 MINUTE)";
    auto out = Run(sql, batch).ValueOrDie();
    assert(out->num_rows() == 3 && out->ValidateFull().ok());
    assert(out->Equals(*Run(sql, batch, 65536, false, false, true).ValueOrDie(), true));
    for (int i = 0; i < 3; ++i) {
        assert(Cell(out, 3, i) == "input_end");
        if (Cell(out, 0, i) == "b") {
            assert(Cell(out, 1, i) == "0" && Cell(out, 4, i) == "1" && Cell(out, 5, i) == "0");
            for (int j = 6; j <= 9; ++j) assert(out->column(j)->IsNull(i));
        } else if (Cell(out, 1, i) == "0") {
            assert(Cell(out, 2, i) == "300000" && Cell(out, 4, i) == "3" && Cell(out, 5, i) == "2");
            assert(Cell(out, 6, i) == "30" && Cell(out, 7, i) == "15" && Cell(out, 8, i) == "10" &&
                   Cell(out, 9, i) == "20");
        } else
            assert(Cell(out, 1, i) == "300000" && Cell(out, 2, i) == "600000" && Cell(out, 6, i) == "12" &&
                   Cell(out, 7, i) == "6");
    }
    auto empty = Run(sql, batch->Slice(0, 0)).ValueOrDie();
    assert(empty->num_rows() == 0 && empty->schema()->Equals(*out->schema(), true));
    auto global = Run("SELECT count(*),count(ms),sum(ms),avg(ms) FROM dataframe.r WHERE ms>100", batch).ValueOrDie();
    assert(global->num_rows() == 1 && Cell(global, 0) == "0" && Cell(global, 1) == "0" &&
           global->column(2)->IsNull(0) && global->column(3)->IsNull(0));
    assert(Run(sql, batch, 1).status().IsCapacityError());
    assert(Run(sql, batch, 65536, true).status().IsCancelled());
    assert(Run(sql, batch, 65536, false, true).status().IsIOError());
    auto keys = Values<arrow::StringBuilder, std::string>({std::nullopt, std::nullopt, "a", "A", "a ", "", "a"});
    auto flags = Values<arrow::BooleanBuilder, bool>({true, true, true, true, true, true, false});
    auto multi = arrow::RecordBatch::Make(
        arrow::schema({arrow::field("app", arrow::utf8()), arrow::field("ok", arrow::boolean())}), 7, {keys, flags});
    auto grouped = Run("SELECT ok,app,COUNT(*) FROM dataframe.r GROUP BY app,ok", multi).ValueOrDie();
    assert(grouped->num_rows() == 6 && grouped->column(1)->null_count() == 1);
    for (int i = 0; i < 6; ++i)
        if (grouped->column(1)->IsNull(i)) assert(Cell(grouped, 2, i) == "2");
}

void TestAggregateNumbers() {
    const auto input = [](const std::shared_ptr<arrow::Array>& values) {
        return arrow::RecordBatch::Make(arrow::schema({arrow::field("x", values->type())}), values->length(), {values});
    };
    const std::string sql = "SELECT sum(x),min(x),max(x),avg(x) FROM dataframe.r";
    auto big = Run(sql, input(Values<arrow::Int64Builder, int64_t>({9007199254740993LL, 2}))).ValueOrDie();
    assert(Cell(big, 0) == "9007199254740995" && Cell(big, 2) == "9007199254740993");
    auto exact = Run(sql, input(Values<arrow::UInt64Builder, uint64_t>({UINT64_MAX}))).ValueOrDie();
    assert(Cell(exact, 0) == "18446744073709551615" && Cell(exact, 1) == Cell(exact, 0));
    assert(!Run(sql, input(Values<arrow::Int64Builder, int64_t>({INT64_MAX, 1}))).ok());
    assert(!Run(sql, input(Values<arrow::UInt64Builder, uint64_t>({UINT64_MAX, 1}))).ok());
    assert(!Run(sql, input(Values<arrow::DoubleBuilder, double>({INFINITY}))).ok());
    const auto floats = Run(sql, input(Values<arrow::DoubleBuilder, double>({1e18, 0.5, -1e18}))).ValueOrDie();
    assert(std::abs(std::stod(Cell(floats, 0)) - 0.5) < 1e-9);
    const std::string win =
        "SELECT window_start,window_end,window_status,count(*) FROM dataframe.r WINDOW TUMBLING(x,INTERVAL 5 MINUTE)";
    for (auto [unit, scale] : std::vector<std::pair<std::string, int64_t>>{
             {"unix_s", 1}, {"unix_ms", 1000}, {"unix_us", 1000000}, {"unix_ns", 1000000000}}) {
        auto times = Values<arrow::Int64Builder, int64_t>({-1, 300 * scale - 1, 300 * scale, 900 * scale});
        auto field = arrow::field("x", arrow::int64(), true, arrow::key_value_metadata({"unit"}, {unit}));
        auto timed = arrow::RecordBatch::Make(arrow::schema({field}), 4, {times});
        auto windows = Run(win, timed).ValueOrDie();
        assert(windows->num_rows() == 4 && Cell(windows, 0) == "-300000" && Cell(windows, 0, 1) == "0" &&
               Cell(windows, 0, 2) == "300000" && Cell(windows, 0, 3) == "900000");
        if (unit != "unix_ms")
            assert(!Run("SELECT window_start,window_end,window_status,count(*) FROM dataframe.r WINDOW TUMBLING(x UNIT "
                        "unix_ms,INTERVAL 5 MINUTE)",
                        timed)
                        .ok());
        if (unit == "unix_ns") {
            auto zoned = times->View(arrow::timestamp(arrow::TimeUnit::NANO, "UTC")).ValueOrDie();
            assert(Run(win, input(zoned)).ValueOrDie()->Equals(*windows));
        }
    }
    const std::string sec =
        "SELECT window_start,window_end,window_status,count(*) FROM dataframe.r WINDOW TUMBLING(x UNIT unix_s,INTERVAL "
        "1 HOUR)";
    assert(!Run(sec, input(Values<arrow::Int64Builder, int64_t>({std::nullopt}))).ok());
    assert(!Run(sec, input(Values<arrow::Int64Builder, int64_t>({INT64_MAX}))).ok());
}
}  // namespace

void TestSqlAggregation() {
    TestAggregateRows();
    TestStreamAggregation();
    TestAggregateNumbers();
    SqlParser parser;
    auto schema = arrow::schema({arrow::field("ts", arrow::int64()), arrow::field("app", arrow::utf8()),
                                 arrow::field("ms", arrow::int32()), arrow::field("ok", arrow::boolean())});
    AggregatePlan plan;
    std::string error;
    auto parse = [&](const std::string& sql) {
        auto stmt = parser.Parse(sql);
        assert(stmt.error.empty() && stmt.aggregation);
        assert(BindAggregation(stmt.aggregation, schema, &plan, &error));
        return stmt;
    };
    parse("SELECT count(*), sum(ms), AVG(ms), MIN(ms), MAX(ms) FROM dataframe.requests");
    assert(plan.output->field_names() ==
           std::vector<std::string>({"COUNT(*)", "SUM(ms)", "AVG(ms)", "MIN(ms)", "MAX(ms)"}));
    assert(!plan.output->field(0)->nullable() && plan.output->field(1)->type()->id() == arrow::Type::INT64);
    assert(plan.output->field(2)->type()->id() == arrow::Type::DOUBLE &&
           plan.output->field(3)->type()->id() == arrow::Type::INT32);
    parse("SELECT COUNT(ms) AS n, app AS service, ok FROM dataframe.requests GROUP BY ok, app");
    assert(plan.keys == std::vector<int>({3, 1}) && plan.output->field(1)->name() == "service");
    const std::string window = " WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE)";
    const std::string projected = "SELECT window_start, window_end, window_status, count(*) AS n";
    for (const std::string type : {"sqlite", "mysql", "postgres", "clickhouse"}) {
        const auto channel = type + ".work.";
        for (const std::string tail : {"", " HAVING COUNT(*) > 0"}) {
            const std::string select = "SELECT app, AVG(ms) AS latency FROM ";
            const auto body = "requests WHERE ms >= 10 GROUP BY app" + tail;
            auto source = parser.Parse(select + channel + body + " INTO dataframe.means");
            assert(source.error.empty() && !source.aggregation && source.stage_filters.empty());
            assert(source.DatabaseQuery() == select + body);
        }
        for (const std::string projection : {"COUNT(*)", "SUM(ms)", "COUNT(*), AVG(ms)", "SUM(missing)"}) {
            const auto select = "SELECT " + projection + " FROM ";
            auto source = parser.Parse(select + channel + "requests");
            assert(source.error.empty() && !source.aggregation && source.DatabaseQuery() == select + "requests");
        }
        parse(projected + " FROM " + channel + "requests" + window);
        assert(!plan.query->explicit_delay && plan.query->width_ms == 300000);
        assert(!parser.Parse(projected + " FROM " + channel + "requests" + window + " HAVING 1=1").error.empty());
    }
    auto chain = parse(
        "SELECT app, AVG(ms) AS mean FROM dataframe.r WHERE ms>=0 GROUP BY app "
        "USING builtin.passthrough WHERE mean>2 THEN statistic.hist WITH value_column='mean' "
        "INTO dataframe.distribution");
    assert(plan.filter && plan.output->GetFieldByName("mean")->type()->id() == arrow::Type::DOUBLE);
    assert(chain.operators.size() == 2 && chain.operator_with_params[1].at("value_column") == "mean");
    assert(chain.stage_filters.size() == 1 && chain.stage_filters[0].after_stage == 1 &&
           chain.stage_filters[0].filter_text == "mean>2");
    for (const auto& source : {"dataframe.r", "sqlite.work.r"}) {
        auto finite = parse(projected + " FROM " + source + window + " USING builtin.passthrough");
        assert(finite.HasOperator() && !finite.aggregation->explicit_delay && plan.query->width_ms == 300000);
    }
    parse("SELECT count(*) AS n FROM dataframe.r USING builtin.passthrough");
    const auto stream = projected + " FROM kafka.requests" + window;
    const std::string sink = " INTO kafka.results";
    parse(stream + sink);
    assert(!plan.query->explicit_delay && plan.query->delay_ms == 0);
    parse(stream + " WATERMARK DELAY INTERVAL 10 SECOND" + sink);
    assert(plan.query->delay_ms == 10000);
    parse(stream + " WATERMARK DELAY INTERVAL 2 HOUR" + sink);
    assert(plan.query->delay_ms == 7200000);
    parse(stream + " WATERMARK DELAY INTERVAL 0 MINUTE" + sink);
    assert(plan.query->explicit_delay && plan.query->delay_ms == 0);
    parse(projected + " FROM telemetry.requests" + window + " WATERMARK DELAY INTERVAL 2 SECOND INTO events.out");
    assert(plan.query->explicit_delay && plan.query->delay_ms == 2000);
    for (const auto& bad : {"-1 SECOND", "1 DAY", "1.5 HOUR", "9223372036854775807 SECOND", "1 MINUTE EXTRA"})
        assert(!parser.Parse(stream + " WATERMARK DELAY INTERVAL " + bad + sink).error.empty());
    parse(projected + " FROM dataframe.requests" + window);
    assert(!plan.query->explicit_delay);
    auto stmt = parse(projected +
                      ", app FROM dataframe.requests WHERE app != 'GROUP BY' AND (ms IS NULL OR ms>=0) GROUP BY app" +
                      window + " INTO dataframe.out");
    assert(stmt.where_clause == "app != 'GROUP BY' AND (ms IS NULL OR ms>=0)" && plan.filter);
    assert(plan.unit == "unix_ms" && plan.query->width_ms == 300000 && plan.time_field == 0);
    assert(plan.output->field(0)->metadata()->Get("unit").ValueOrDie() == "unix_ms");
    auto reserved = parser.Parse(projected + " FROM dataframe.requests WHERE window_start > 0" + window);
    assert(!reserved.error.empty());
    for (const auto& sql : std::vector<std::string>{
             "SELECT app, count(*) FROM dataframe.r",
             "SELECT count(*) FROM dataframe.r GROUP BY app",
             "SELECT app, app, count(*) FROM dataframe.r GROUP BY app",
             "SELECT app, count(*) FROM dataframe.r GROUP BY app,app",
             "SELECT count(*) AS n, sum(ms) AS n FROM dataframe.r",
             "SELECT sum(app) FROM dataframe.r",
             "SELECT sum(missing) FROM dataframe.requests",
             "SELECT count(*) FROM dataframe.r WHERE missing=1",
             "SELECT count(*) FROM dataframe.r HAVING count(*)>1",
             "SELECT count(distinct app) FROM dataframe.r",
             "SELECT sum(avg(ms)) FROM dataframe.r",
             "SELECT count(*) FROM dataframe.r ORDER BY ms",
             "SELECT count(*) FROM dataframe.r" + window,
             "SELECT count(*) AS window_status, window_start, window_end FROM dataframe.r" + window,
             projected + " FROM dataframe.r WINDOW TUMBLING(ts, INTERVAL 5 MINUTE)",
             projected + " FROM dataframe.r WINDOW TUMBLING(ts UNIT unix_ms, INTERVAL 0 MINUTE)",
             projected + " FROM sqlite.work.r WINDOW TUMBLING(ts UNIT unix_ms, INTERVAL 99999999999999999 HOUR)",
             "SELECT count(*) FROM kafka.logs" + sink,
             "SELECT app,count(*) FROM kafka.logs GROUP BY app" + sink,
             projected + " FROM kafka.logs WINDOW TUMBLING(ts,INTERVAL 1 SECOND)" + sink,
             "SELECT count(*) FROM dataframe.r GROUP BY broken",
             "SELECT count(*) FROM dataframe.r INTO mysql.work.out"}) {
        auto bad = parser.Parse(sql);
        assert(!bad.error.empty() || (bad.aggregation && !BindAggregation(bad.aggregation, schema, &plan, &error)));
    }
    for (const auto& sql :
         {"SELECT app FROM dataframe.r", "SELECT app,COUNT(*) FROM sqlite.work.r GROUP BY app HAVING COUNT(*)>1",
          "SELECT COUNT(*) FROM sqlite.work.r AS r", "SELECT COUNT(*) FROM sqlite.work.r WINDOW w AS (ORDER BY ts)",
          "SELECT count(DISTINCT app) FROM sqlite.work.r", "SELECT COUNT(*) FROM sqlite.work.r WHERE app LIKE 'a%'",
          "SELECT SUM(ms+1) FROM sqlite.work.r", "SELECT SUM(ms) FROM sqlite.work.r USING builtin.passthrough"}) {
        auto plain = parser.Parse(sql);
        assert(plain.error.empty() && !plain.aggregation);
    }
}
