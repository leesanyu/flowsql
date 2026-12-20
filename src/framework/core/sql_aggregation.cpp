// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#ifdef FLOWSQL_AGGREGATE_PROBE
#include <tests/test_task/aggregate_probe.h>
#endif

#include "sql_aggregation.h"

#include <arrow/api.h>
#include <arrow/util/byte_size.h>
#include <framework/interfaces/istream_window.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <variant>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include "filter_binding.h"
#include "filter_executor.h"

namespace flowsql {
#ifdef FLOWSQL_AGGREGATE_PROBE
testing::AggregateProbe& testing::Probe() {
    static thread_local AggregateProbe probe;
    return probe;
}
#endif
namespace {
std::string FieldUnit(const arrow::Field& field) {
    const auto& metadata = field.metadata();
    return metadata && metadata->Contains("unit") ? *metadata->Get("unit") : "";
}
}  // namespace

bool BindAggregation(const std::shared_ptr<const AggregateQuery>& query, const std::shared_ptr<arrow::Schema>& schema,
                     AggregatePlan* plan, std::string* error) {
    auto fail = [&](std::string detail) {
        *error = "aggregate_bind: " + detail;
        return false;
    };
    AggregatePlan bound;
    bound.query = query;
    bound.input = schema;
    if (query->filter && BindFilterExpression(schema, query->filter, &bound.filter, error) != FilterBindError::kNone)
        return fail(*error);
    for (const auto& key : query->keys) {
        const int index = schema->GetFieldIndex(key);
        if (index < 0) return fail("unknown or ambiguous key " + key);
        bound.keys.push_back(index);
    }
    if (query->width_ms) {
        bound.time_field = schema->GetFieldIndex(query->time_field);
        if (bound.time_field < 0) return fail("unknown or ambiguous time field " + query->time_field);
        const auto& field = *schema->field(bound.time_field);
        if (field.type()->id() == arrow::Type::TIMESTAMP) {
            const auto& timestamp = static_cast<const arrow::TimestampType&>(*field.type());
            if (!query->unit.empty() || timestamp.timezone().empty())
                return fail("timestamp requires timezone, no UNIT");
            constexpr const char* units[] = {"unix_s", "unix_ms", "unix_us", "unix_ns"};
            bound.unit = units[timestamp.unit()];
        } else {
            const auto unit = FieldUnit(field);
            if (!unit.empty() && !query->unit.empty() && unit != query->unit) return fail("conflicting time unit");
            bound.unit = unit.empty() ? query->unit : unit;
            if (field.type()->id() != arrow::Type::INT64 || (bound.unit != "unix_s" && bound.unit != "unix_ms" &&
                                                             bound.unit != "unix_us" && bound.unit != "unix_ns"))
                return fail("expected int64 with explicit Unix unit or timestamp with timezone");
        }
    }
    arrow::FieldVector result;
    for (const auto& col : query->columns) {
        const int index = col.field.empty() ? -1 : schema->GetFieldIndex(col.field);
        if (index < 0 && !col.field.empty()) return fail("unknown or ambiguous field " + col.field);
        bound.fields.push_back(index);
        const auto input = index < 0 ? nullptr : schema->field(index);
        if (input && input->metadata() && input->metadata()->Contains("native_type") &&
            *input->metadata()->Get("native_type") == "decimal")
            return fail("Decimal input is not supported: " + col.field);
        auto type = input ? input->type() : nullptr;
        const bool integer = type && arrow::is_integer(type->id());
        const bool numeric =
            integer || (type && (type->id() == arrow::Type::FLOAT || type->id() == arrow::Type::DOUBLE));
        const bool key = integer || (type && (type->id() == arrow::Type::BOOL || type->id() == arrow::Type::STRING));
        switch (col.kind) {
            case AggregateKind::Key:
                if (!key) return fail("invalid key type: " + col.field);
                result.push_back(input->WithName(col.name));
                break;
            case AggregateKind::Start:
            case AggregateKind::End:
                result.push_back(
                    arrow::field(col.name, arrow::int64(), false, arrow::key_value_metadata({"unit"}, {"unix_ms"})));
                break;
            case AggregateKind::Status:
                result.push_back(arrow::field(col.name, arrow::utf8(), false));
                break;
            case AggregateKind::Count:
                if (input && !key && !numeric) return fail("invalid count type: " + col.field);
                result.push_back(arrow::field(col.name, arrow::int64(), false,
                                              arrow::key_value_metadata({"unit"}, {input ? "values" : "rows"})));
                break;
            default:
                if (!numeric) return fail("numeric input required: " + col.field);
                if (col.kind == AggregateKind::Avg || (col.kind == AggregateKind::Sum && !integer))
                    type = arrow::float64();
                else if (col.kind == AggregateKind::Sum)
                    type = arrow::is_signed_integer(type->id()) ? arrow::int64() : arrow::uint64();
                const auto unit = FieldUnit(*input);
                result.push_back(arrow::field(col.name, type, true,
                                              unit.empty() ? nullptr : arrow::key_value_metadata({"unit"}, {unit})));
        }
    }
    bound.output = arrow::schema(std::move(result));
    *plan = std::move(bound);
    return true;
}

namespace {
using Wide = __int128;
using KeyPart = std::variant<std::monostate, Wide, std::string>;
using GroupKey = std::pair<int64_t, std::vector<KeyPart>>;

std::string WideText(Wide value) {
    if (value == 0) return "0";
    const bool negative = value < 0;
    unsigned __int128 magnitude = negative ? -static_cast<unsigned __int128>(value) : value;
    std::string text;
    while (magnitude) {
        text.push_back(static_cast<char>('0' + magnitude % 10));
        magnitude /= 10;
    }
    if (negative) text.push_back('-');
    std::reverse(text.begin(), text.end());
    return text;
}

bool ParseWide(const rapidjson::Value& value, Wide* out) {
    if (!value.IsString() || value.GetStringLength() == 0) return false;
    const std::string text(value.GetString(), value.GetStringLength());
    size_t offset = 0;
    bool negative = false;
    if (text[0] == '-') {
        negative = true;
        offset = 1;
    }
    if (offset == text.size()) return false;
    using UnsignedWide = unsigned __int128;
    const UnsignedWide max_signed = (static_cast<UnsignedWide>(-1) >> 1);
    const UnsignedWide limit = negative ? max_signed + 1 : max_signed;
    UnsignedWide magnitude = 0;
    for (; offset < text.size(); ++offset) {
        if (text[offset] < '0' || text[offset] > '9') return false;
        const auto digit = static_cast<UnsignedWide>(text[offset] - '0');
        if (magnitude > (limit - digit) / 10) return false;
        magnitude = magnitude * 10 + digit;
    }
    *out = negative && magnitude ? -static_cast<Wide>(magnitude - 1) - 1 : static_cast<Wide>(magnitude);
    return true;
}

std::string RealText(long double value) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::setprecision(std::numeric_limits<long double>::max_digits10) << value;
    return stream.str();
}

bool ParseReal(const rapidjson::Value& value, long double* out) {
    if (!value.IsString()) return false;
    std::istringstream stream(std::string(value.GetString(), value.GetStringLength()));
    stream.imbue(std::locale::classic());
    return (stream >> std::noskipws >> *out) && stream.eof() && std::isfinite(*out);
}

Wide Integer(const arrow::Array& array, int64_t row) {
    switch (array.type_id()) {
        case arrow::Type::BOOL:
            return static_cast<const arrow::BooleanArray&>(array).Value(row);
        case arrow::Type::INT8:
            return static_cast<const arrow::Int8Array&>(array).Value(row);
        case arrow::Type::INT16:
            return static_cast<const arrow::Int16Array&>(array).Value(row);
        case arrow::Type::INT32:
            return static_cast<const arrow::Int32Array&>(array).Value(row);
        case arrow::Type::INT64:
            return static_cast<const arrow::Int64Array&>(array).Value(row);
        case arrow::Type::UINT8:
            return static_cast<const arrow::UInt8Array&>(array).Value(row);
        case arrow::Type::UINT16:
            return static_cast<const arrow::UInt16Array&>(array).Value(row);
        case arrow::Type::UINT32:
            return static_cast<const arrow::UInt32Array&>(array).Value(row);
        case arrow::Type::UINT64:
            return static_cast<const arrow::UInt64Array&>(array).Value(row);
        case arrow::Type::TIMESTAMP:
            return static_cast<const arrow::TimestampArray&>(array).Value(row);
        default:
            throw std::logic_error("unbound aggregate integer type");
    }
}

arrow::Result<Wide> EventNanos(const AggregatePlan& plan, const arrow::Array& time, int64_t row) {
    if (time.IsNull(row)) return arrow::Status::Invalid("aggregate_time: NULL event time");
    const Wide nanos = Integer(time, row) * (plan.unit == "unix_s"    ? 1000000000
                                             : plan.unit == "unix_ms" ? 1000000
                                             : plan.unit == "unix_us" ? 1000
                                                                      : 1);
    return nanos;
}
arrow::Result<int64_t> WindowStart(const AggregatePlan& plan, Wide nanos) {
    const Wide width = plan.query->width_ms;
    const Wide divisor = width * 1000000;
    // C++ truncates towards zero; a negative non-integral quotient belongs to the preceding bucket.
    const Wide start = (nanos / divisor - (nanos % divisor < 0)) * width;
    if (start < INT64_MIN || start + width > INT64_MAX)
        return arrow::Status::Invalid("aggregate_time: window boundary overflow");
    return static_cast<int64_t>(start);
}

struct Accumulator {
    int64_t n = 0;
    Wide integer = 0;
    long double real = 0, correction = 0;

    arrow::Status Add(AggregateKind kind, const arrow::Array* array, int64_t row) {
        if (array && array->IsNull(row)) return arrow::Status::OK();
        if (n == INT64_MAX) return arrow::Status::Invalid("aggregate_overflow: count");
        ++n;
        if (array && (array->type_id() == arrow::Type::FLOAT || array->type_id() == arrow::Type::DOUBLE)) {
            const long double value = array->type_id() == arrow::Type::FLOAT
                                          ? static_cast<const arrow::FloatArray*>(array)->Value(row)
                                          : static_cast<const arrow::DoubleArray*>(array)->Value(row);
            if (!std::isfinite(value)) return arrow::Status::Invalid("aggregate_numeric: non-finite input");
            if (kind == AggregateKind::Max)
                real = n == 1 ? value : std::max(real, value);
            else if (kind == AggregateKind::Min)
                real = n == 1 ? value : std::min(real, value);
            else if (kind != AggregateKind::Count) {
                // Neumaier compensation keeps small terms when adjacent magnitudes differ.
                const long double sum = real + value;
                correction += std::abs(real) >= std::abs(value) ? (real - sum) + value : (value - sum) + real;
                real = sum;
            }
        } else if (kind != AggregateKind::Count) {
            const Wide value = Integer(*array, row);
            if (kind == AggregateKind::Max)
                integer = n == 1 ? value : std::max(integer, value);
            else if (kind == AggregateKind::Min)
                integer = n == 1 ? value : std::min(integer, value);
            else
                integer += value;
        }
        return arrow::Status::OK();
    }

    arrow::Status Append(AggregateKind kind, arrow::ArrayBuilder* builder) const {
        if (kind == AggregateKind::Count) return static_cast<arrow::Int64Builder*>(builder)->Append(n);
        if (!n) return builder->AppendNull();
        const auto& type = builder->type();
        if (arrow::is_integer(type->id())) {
            if (arrow::is_signed_integer(type->id()) ? (integer < INT64_MIN || integer > INT64_MAX)
                                                     : integer > UINT64_MAX)
                return arrow::Status::Invalid("aggregate_overflow: integer sum");
            ARROW_ASSIGN_OR_RAISE(auto value, arrow::MakeScalar(type, integer));
            return builder->AppendScalar(*value);
        }
        const long double sum = static_cast<long double>(integer) + real + correction;
        const double value = static_cast<double>(kind == AggregateKind::Avg ? sum / n : sum);
        if (!std::isfinite(value)) return arrow::Status::Invalid("aggregate_overflow: non-finite result");
        ARROW_ASSIGN_OR_RAISE(auto scalar, arrow::MakeScalar(type, value));
        return builder->AppendScalar(*scalar);
    }
};

arrow::Status AppendKey(const KeyPart& key, arrow::ArrayBuilder* builder) {
    if (auto text = std::get_if<std::string>(&key)) return static_cast<arrow::StringBuilder*>(builder)->Append(*text);
    if (auto integer = std::get_if<Wide>(&key)) {
        ARROW_ASSIGN_OR_RAISE(auto value, arrow::MakeScalar(builder->type(), *integer));
        return builder->AppendScalar(*value);
    }
    return builder->AppendNull();
}

struct Group {
    std::vector<Accumulator> cells;
    uint64_t bytes;
};
struct AggregateTable {
    AggregatePlan plan;
    WindowLimits limits;
    std::function<bool()> interrupted;
    const AggregateQuery& query = *plan.query;
    using Groups = std::map<GroupKey, Group>;
    Groups groups;
    const uint64_t group_bytes = sizeof(Groups::value_type) + 4 * sizeof(void*) + sizeof(KeyPart) * plan.keys.size() +
                                 sizeof(Accumulator) * query.columns.size();
    uint64_t remaining = limits.state_bytes;

    template <class Visit>
    arrow::Status Process(const std::shared_ptr<arrow::RecordBatch>& batch, Visit visit) {
        if (!plan.input->Equals(*batch->schema(), true))
            return arrow::Status::Invalid("aggregate_read: schema changed");
        std::shared_ptr<arrow::BooleanArray> mask;
        std::string reason;
        if (plan.filter && EvaluateFilterMask(batch, plan.filter, &mask, &reason) != FilterEvalError::kNone)
            return arrow::Status::Invalid("aggregate_filter: ", reason);
        for (int64_t row = 0; row < batch->num_rows(); ++row) {
            if (row % 1024 == 0 && interrupted()) return arrow::Status::Cancelled("aggregate_cancel: interrupted");
            if (mask && (mask->IsNull(row) || !mask->Value(row))) continue;
            Wide nanos = 0;
            int64_t start = 0;
            if (query.width_ms) {
                ARROW_ASSIGN_OR_RAISE(nanos, EventNanos(plan, *batch->column(plan.time_field), row));
                ARROW_ASSIGN_OR_RAISE(start, WindowStart(plan, nanos));
            }
            ARROW_RETURN_NOT_OK(visit(row, start, nanos));
        }
        return arrow::Status::OK();
    }
    arrow::Status Add(const std::shared_ptr<arrow::RecordBatch>& batch, int64_t row, int64_t start) {
        GroupKey key;
        key.first = start;
        key.second.reserve(plan.keys.size());
        uint64_t bytes = group_bytes;
        for (auto index : plan.keys) {
            const auto& array = *batch->column(index);
            if (array.IsNull(row))
                key.second.emplace_back();
            else if (array.type_id() == arrow::Type::STRING) {
                auto text = static_cast<const arrow::StringArray&>(array).GetView(row);
                bytes += text.size() + 1;
                if (bytes > limits.state_bytes) return arrow::Status::CapacityError("aggregate_budget: key");
                key.second.emplace_back(std::string(text));
            } else
                key.second.emplace_back(Integer(array, row));
        }
        auto it = groups.lower_bound(key);
        if (it == groups.end() || key < it->first) {
            if (groups.size() >= limits.max_groups || bytes > remaining)
                return arrow::Status::CapacityError("aggregate_budget: state");
            remaining -= bytes;
            it = groups.emplace_hint(it, std::move(key), Group{std::vector<Accumulator>(query.columns.size()), bytes});
        }
        for (size_t i = 0; i < query.columns.size(); ++i) {
            const auto kind = query.columns[i].kind;
            if (kind < AggregateKind::Count) continue;
            const auto* array = plan.fields[i] < 0 ? nullptr : batch->column(plan.fields[i]).get();
            ARROW_RETURN_NOT_OK(it->second.cells[i].Add(kind, array, row));
        }

        return arrow::Status::OK();
    }
    AggregateBatch Result(Groups::iterator last, size_t count, const char* status) {
        arrow::ArrayVector arrays;
        for (size_t i = 0; i < query.columns.size(); ++i) {
            ARROW_ASSIGN_OR_RAISE(auto builder, arrow::MakeBuilder(plan.output->field(i)->type()));
            const auto kind = query.columns[i].kind;
            const auto part = std::find(plan.keys.begin(), plan.keys.end(), plan.fields[i]) - plan.keys.begin();
            for (auto it = groups.begin(); it != last; ++it) {
                const auto& key = it->first;
                const auto& cells = it->second.cells;
                if (builder->length() % 1024 == 0 && interrupted())
                    return arrow::Status::Cancelled("aggregate_cancel: interrupted");
                switch (kind) {
                    case AggregateKind::Key:
                        ARROW_RETURN_NOT_OK(AppendKey(key.second[part], builder.get()));
                        break;
                    case AggregateKind::Start:
                    case AggregateKind::End:
                        ARROW_RETURN_NOT_OK(
                            static_cast<arrow::Int64Builder*>(builder.get())
                                ->Append(key.first + (kind == AggregateKind::End ? query.width_ms : 0)));
                        break;
                    case AggregateKind::Status:
                        ARROW_RETURN_NOT_OK(static_cast<arrow::StringBuilder*>(builder.get())->Append(status));
                        break;
                    default:
                        ARROW_RETURN_NOT_OK(cells[i].Append(kind, builder.get()));
                }
            }
            ARROW_ASSIGN_OR_RAISE(auto array, builder->Finish());
            arrays.push_back(std::move(array));
        }
        auto result = arrow::RecordBatch::Make(plan.output, count, std::move(arrays));
        if (static_cast<uint64_t>(arrow::util::TotalBufferSize(*result)) > limits.state_bytes)
            return arrow::Status::CapacityError("aggregate_budget: result");
        return result;
    }
};
}  // namespace

AggregateBatch ComputeAggregation(const AggregatePlan& plan, const std::function<AggregateBatch()>& next,
                                  uint64_t budget_bytes, const std::function<bool()>& interrupted) {
#ifdef FLOWSQL_AGGREGATE_PROBE
    auto& probe = testing::Probe();
    ++probe.aggregates;
    testing::Timer timer{probe.aggregate_ms};
    probe.active = true;
    struct Lifetime {
        ~Lifetime() { testing::Probe().active = false; }
    } lifetime;
#endif
    AggregateTable table{plan, {UINT64_MAX, budget_bytes}, interrupted};
    if (plan.keys.empty() && !plan.query->width_ms) {
        if (table.group_bytes > budget_bytes) return arrow::Status::CapacityError("aggregate_budget: state");
        table.groups[{}].cells.resize(plan.query->columns.size());
    }
    while (true) {
        if (interrupted()) return arrow::Status::Cancelled("aggregate_cancel: interrupted");
        ARROW_ASSIGN_OR_RAISE(auto batch, next());
        if (!batch) break;
        ARROW_RETURN_NOT_OK(
            table.Process(batch, [&](int64_t row, int64_t start, Wide) { return table.Add(batch, row, start); }));
    }
    auto result = table.Result(table.groups.end(), table.groups.size(), "input_end");
#ifdef FLOWSQL_AGGREGATE_PROBE
    if (result.ok()) probe.output = *result;
#endif
    return result;
}

struct StreamAggregation::State {
    AggregateTable table;
    DeliverWindows deliver;
    std::map<int32_t, std::optional<Wide>> progress;
    std::multiset<Wide> maxima;
    std::optional<Wide> watermark;
    WindowProgress summary;

    State(AggregatePlan plan, const std::vector<int32_t>& partitions, WindowLimits limits, DeliverWindows send,
          std::function<bool()> interrupted)
        : table{std::move(plan), limits, std::move(interrupted)}, deliver(std::move(send)) {
        for (auto p : partitions) progress.emplace(p, std::nullopt);
        summary.partitions_without_progress = progress.size();
    }
    bool Closed(int64_t start) const { return watermark && Wide(start + table.query.width_ms) * 1000000 <= *watermark; }
    arrow::Status Flush(bool stopped) {
        auto& groups = table.groups;
        while (!groups.empty()) {
            const auto start = groups.begin()->first.first;
            if (!stopped && !Closed(start)) break;
            auto last = groups.begin();
            int64_t count = 0;
            // Deliver one window at a time, with a bounded page even for a high-cardinality window.
            while (last != groups.end() && last->first.first == start && count < 256) {
                ++count;
                ++last;
            }
            ARROW_ASSIGN_OR_RAISE(auto result, table.Result(last, count, stopped ? "stopped" : "watermark"));
            if (table.interrupted()) return arrow::Status::Cancelled("window_cancel");
            const auto receipt = deliver(result);
            (stopped ? summary.stopped_rows : summary.closed_rows) += receipt.confirmed;
            summary.active_groups -= receipt.confirmed;
            if (!receipt.success || receipt.confirmed != count) return arrow::Status::IOError("window_delivery");
            for (auto it = groups.begin(); it != last; ++it) table.remaining += it->second.bytes;
            groups.erase(groups.begin(), last);
        }
        return arrow::Status::OK();
    }
    arrow::Status Process(const WindowBatch& input) {
        const auto& batch = input.rows;
        const auto& ids = input.partitions;
        if (!ids || ids->length() != batch->num_rows() || ids->null_count())
            return arrow::Status::Invalid("window_partition: missing partition");
        // Ownership covers the entire block, including filtered rows that will be acknowledged.
        for (int64_t row = 0; row < ids->length(); ++row)
            if (!progress.count(ids->Value(row))) return arrow::Status::Invalid("window_partition: outside assignment");
        return table.Process(batch, [&](int64_t row, int64_t start, Wide nanos) -> arrow::Status {
            if (Closed(start)) return arrow::Status::Invalid("window_late: window already closed");
            auto added = table.Add(batch, row, start);
            summary.active_groups = table.groups.size();
            ARROW_RETURN_NOT_OK(added);
            auto& previous = progress.at(ids->Value(row));
            if (previous && nanos <= *previous) return arrow::Status::OK();
            if (previous)
                maxima.erase(maxima.find(*previous));
            else
                --summary.partitions_without_progress;
            previous = nanos;
            maxima.insert(nanos);
            if (summary.partitions_without_progress) return arrow::Status::OK();
            const Wide next = *maxima.begin() - Wide(table.query.delay_ms) * 1000000;
            if (watermark && next == *watermark) return arrow::Status::OK();
            const Wide ms = next / 1000000 - (next % 1000000 < 0);
            if (ms < INT64_MIN) return arrow::Status::Invalid("aggregate_time: watermark overflow");
            watermark = next;
            summary.watermark_ms = static_cast<int64_t>(ms);
            return Flush(false);
        });
    }

    std::string Serialize() const {
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("width_ms");
        writer.Int64(table.query.width_ms);
        writer.Key("delay_ms");
        writer.Int64(table.query.delay_ms);
        writer.Key("partitions");
        writer.StartArray();
        for (const auto& [partition, value] : progress) {
            writer.StartObject();
            writer.Key("partition");
            writer.Int(partition);
            writer.Key("event_ns");
            if (value)
                writer.String(WideText(*value).c_str());
            else
                writer.Null();
            writer.EndObject();
        }
        writer.EndArray();
        writer.Key("watermark_ns");
        if (watermark)
            writer.String(WideText(*watermark).c_str());
        else
            writer.Null();
        writer.Key("closed_rows");
        writer.Uint64(summary.closed_rows);
        writer.Key("stopped_rows");
        writer.Uint64(summary.stopped_rows);
        writer.Key("groups");
        writer.StartArray();
        for (const auto& [key, group] : table.groups) {
            writer.StartObject();
            writer.Key("start");
            writer.Int64(key.first);
            writer.Key("keys");
            writer.StartArray();
            for (const auto& part : key.second) {
                if (std::holds_alternative<std::monostate>(part)) {
                    writer.Null();
                } else if (const auto* integer = std::get_if<Wide>(&part)) {
                    writer.StartObject();
                    writer.Key("integer");
                    writer.String(WideText(*integer).c_str());
                    writer.EndObject();
                } else {
                    writer.StartObject();
                    writer.Key("text");
                    const auto& text = std::get<std::string>(part);
                    writer.String(text.data(), text.size());
                    writer.EndObject();
                }
            }
            writer.EndArray();
            writer.Key("bytes");
            writer.Uint64(group.bytes);
            writer.Key("cells");
            writer.StartArray();
            for (const auto& cell : group.cells) {
                writer.StartObject();
                writer.Key("n");
                writer.Int64(cell.n);
                writer.Key("integer");
                writer.String(WideText(cell.integer).c_str());
                writer.Key("real");
                writer.String(RealText(cell.real).c_str());
                writer.Key("correction");
                writer.String(RealText(cell.correction).c_str());
                writer.EndObject();
            }
            writer.EndArray();
            writer.EndObject();
        }
        writer.EndArray();
        writer.EndObject();
        return buffer.GetString();
    }

    arrow::Status Restore(const std::string& encoded) {
        rapidjson::Document document;
        if (document.Parse(encoded.c_str(), encoded.size()).HasParseError() || !document.IsObject())
            return arrow::Status::Invalid("window_checkpoint: invalid JSON");
        const auto integer = [&](const char* name, int64_t* output) {
            return document.HasMember(name) && document[name].IsInt64() &&
                   ((*output = document[name].GetInt64()), true);
        };
        int64_t width = 0, delay = 0;
        if (!integer("width_ms", &width) || !integer("delay_ms", &delay) || width != table.query.width_ms ||
            delay != table.query.delay_ms || !document.HasMember("partitions") || !document["partitions"].IsArray() ||
            document["partitions"].Size() != progress.size())
            return arrow::Status::Invalid("window_checkpoint: incompatible plan");

        std::map<int32_t, std::optional<Wide>> restored_progress;
        for (const auto& item : document["partitions"].GetArray()) {
            if (!item.IsObject() || !item.HasMember("partition") || !item["partition"].IsInt() ||
                !item.HasMember("event_ns") || restored_progress.count(item["partition"].GetInt()))
                return arrow::Status::Invalid("window_checkpoint: invalid partition progress");
            std::optional<Wide> value;
            if (!item["event_ns"].IsNull()) {
                Wide parsed = 0;
                if (!ParseWide(item["event_ns"], &parsed) || !WindowStart(table.plan, parsed).ok())
                    return arrow::Status::Invalid("window_checkpoint: invalid event time");
                value = parsed;
            }
            restored_progress.emplace(item["partition"].GetInt(), value);
        }
        if (restored_progress.size() != progress.size())
            return arrow::Status::Invalid("window_checkpoint: partition set changed");
        for (const auto& [partition, value] : progress)
            if (!restored_progress.count(partition))
                return arrow::Status::Invalid("window_checkpoint: partition set changed");

        std::optional<Wide> restored_watermark;
        if (!document.HasMember("watermark_ns") || !document.HasMember("closed_rows") ||
            !document["closed_rows"].IsUint64() || !document.HasMember("stopped_rows") ||
            !document["stopped_rows"].IsUint64())
            return arrow::Status::Invalid("window_checkpoint: missing watermark");
        if (!document["watermark_ns"].IsNull()) {
            Wide parsed = 0;
            if (!ParseWide(document["watermark_ns"], &parsed))
                return arrow::Status::Invalid("window_checkpoint: invalid watermark");
            restored_watermark = parsed;
        }
        std::optional<Wide> expected;
        for (const auto& entry : restored_progress) {
            if (!entry.second) {
                expected.reset();
                break;
            }
            Wide candidate = *entry.second - Wide(delay) * 1000000;
            if (!expected || candidate < *expected) expected = candidate;
        }
        if (expected != restored_watermark || document["stopped_rows"].GetUint64() != 0)
            return arrow::Status::Invalid("window_checkpoint: inconsistent progress");
        if (!document.HasMember("groups") || !document["groups"].IsArray())
            return arrow::Status::Invalid("window_checkpoint: missing groups");
        AggregateTable::Groups restored_groups;
        uint64_t used = 0;
        for (const auto& item : document["groups"].GetArray()) {
            if (!item.IsObject() || !item.HasMember("start") || !item["start"].IsInt64() || !item.HasMember("keys") ||
                !item["keys"].IsArray() || item["keys"].Size() != table.plan.keys.size() || !item.HasMember("bytes") ||
                !item["bytes"].IsUint64() || !item.HasMember("cells") || !item["cells"].IsArray() ||
                item["cells"].Size() != table.query.columns.size())
                return arrow::Status::Invalid("window_checkpoint: invalid group");
            GroupKey key;
            key.first = item["start"].GetInt64();
            if (key.first % width || Wide(key.first) + width > INT64_MAX ||
                (restored_watermark && (Wide(key.first) + width) * 1000000 <= *restored_watermark))
                return arrow::Status::Invalid("window_checkpoint: invalid start");
            uint64_t bytes = table.group_bytes;
            for (const auto& part : item["keys"].GetArray()) {
                const bool string_key =
                    table.plan.input->field(table.plan.keys[key.second.size()])->type()->id() == arrow::Type::STRING;
                if (part.IsNull()) {
                    key.second.emplace_back();
                } else if (!string_key && part.IsObject() && part.HasMember("integer") && part["integer"].IsString()) {
                    Wide parsed = 0;
                    if (!ParseWide(part["integer"], &parsed))
                        return arrow::Status::Invalid("window_checkpoint: invalid key");
                    key.second.emplace_back(parsed);
                } else if (string_key && part.IsObject() && part.HasMember("text") && part["text"].IsString()) {
                    bytes += part["text"].GetStringLength() + 1;
                    key.second.emplace_back(std::string(part["text"].GetString(), part["text"].GetStringLength()));
                } else {
                    return arrow::Status::Invalid("window_checkpoint: invalid key");
                }
            }
            Group group;
            group.bytes = item["bytes"].GetUint64();
            if (group.bytes != bytes || group.bytes > table.limits.state_bytes ||
                used > table.limits.state_bytes - group.bytes)
                return arrow::Status::CapacityError("window_checkpoint: state budget");
            for (const auto& cell : item["cells"].GetArray()) {
                if (!cell.IsObject() || !cell.HasMember("n") || !cell["n"].IsInt64() || cell["n"].GetInt64() < 0 ||
                    !cell.HasMember("integer") || !cell.HasMember("real") || !cell.HasMember("correction"))
                    return arrow::Status::Invalid("window_checkpoint: invalid accumulator");
                Accumulator value;
                value.n = cell["n"].GetInt64();
                if (!ParseWide(cell["integer"], &value.integer) || !ParseReal(cell["real"], &value.real) ||
                    !ParseReal(cell["correction"], &value.correction))
                    return arrow::Status::Invalid("window_checkpoint: invalid accumulator");
                group.cells.push_back(value);
            }
            if (!restored_groups.emplace(std::move(key), std::move(group)).second)
                return arrow::Status::Invalid("window_checkpoint: duplicate group");
            used += item["bytes"].GetUint64();
            if (restored_groups.size() > table.limits.max_groups)
                return arrow::Status::CapacityError("window_checkpoint: group budget");
        }
        progress = std::move(restored_progress);
        watermark = restored_watermark;
        maxima.clear();
        summary = {};
        summary.partitions_without_progress = 0;
        for (const auto& [partition, value] : progress) {
            if (value)
                maxima.insert(*value);
            else
                ++summary.partitions_without_progress;
        }
        summary.watermark_ms =
            watermark ? std::optional<int64_t>(static_cast<int64_t>(*watermark / 1000000 - (*watermark % 1000000 < 0)))
                      : std::nullopt;
        summary.closed_rows = document["closed_rows"].GetUint64();
        summary.stopped_rows = document["stopped_rows"].GetUint64();
        summary.active_groups = restored_groups.size();
        table.groups = std::move(restored_groups);
        table.remaining = table.limits.state_bytes - used;
        return arrow::Status::OK();
    }
};
StreamAggregation::StreamAggregation(AggregatePlan plan, const std::vector<int32_t>& partitions, WindowLimits limits,
                                     DeliverWindows deliver, std::function<bool()> interrupted)
    : state_(std::make_unique<State>(std::move(plan), partitions, limits, std::move(deliver), std::move(interrupted))) {
}
StreamAggregation::~StreamAggregation() = default;
arrow::Status StreamAggregation::Process(const WindowBatch& batch) { return state_->Process(batch); }
arrow::Status StreamAggregation::Stop() { return state_->Flush(true); }
WindowProgress StreamAggregation::Progress() const {
    auto result = state_->summary;
    result.state_bytes = state_->table.limits.state_bytes - state_->table.remaining;
    return result;
}
std::string StreamAggregation::SerializeCheckpoint() const { return state_->Serialize(); }
arrow::Status StreamAggregation::RestoreCheckpoint(const std::string& checkpoint) {
    return state_->Restore(checkpoint);
}
}  // namespace flowsql
