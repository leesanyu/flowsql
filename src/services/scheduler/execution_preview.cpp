// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/api.h>
#include <framework/core/filter_executor.h>
#include <framework/core/json_error_builder.h>
#include <framework/core/sql_parser.h>
#include <framework/interfaces/iblock_stream_schema.h>
#include <framework/interfaces/idatabase_channel.h>
#include <framework/interfaces/idataframe_metadata.h>
#include <framework/interfaces/ioperator_catalog.h>
#include <framework/interfaces/ioperator_registry.h>
#include <common/semantic_context.hpp>
#include "scheduler_internal_utils.h"
#include "scheduler_plugin.h"

namespace flowsql::scheduler {
namespace {
using namespace dataset;
using Schema = std::shared_ptr<arrow::Schema>;

Value Fields(const Schema& schema, Alloc& a) {
    if (!schema) return {};
    Value fields(rapidjson::kArrayType);
    for (const auto& field : schema->fields()) {
        Value item(rapidjson::kObjectType);
        Set(item, "name", field->name(), a);
        Set(item, "type", field->type()->ToString(), a);
        const auto& metadata = field->metadata();
        if (metadata && metadata->Contains("unit")) Set(item, "unit", *metadata->Get("unit"), a);
        fields.PushBack(item, a);
    }
    return fields;
}

// Only the catalog's structural columns may leave the provider. No query reader or sample is opened.
Value CatalogFields(IQuerier* querier, const Value& locator, Alloc& a) {
    Value fields;
    if (!locator.HasMember("table")) return fields;
    querier->Traverse(IID_CHANNEL_DATASET_DESCRIPTOR, [&](void* p) {
        auto* provider = static_cast<IChannelDatasetDescriptor*>(p);
        if (std::string_view(provider->ProviderId()) != "database") return 0;
        ChannelDatasetSnapshot snapshot;
        DataSemanticsError issue;
        if (provider->Describe({Encode(locator)}, &snapshot, &issue)) return -1;
        Json document;
        if (document.Parse(snapshot.document_json->c_str()).HasParseError() || !document.IsObject() ||
            !document.HasMember("fields") || !document["fields"].IsArray())
            return -1;
        fields.SetArray();
        for (const auto& column : document["fields"].GetArray()) {
            Value item(rapidjson::kObjectType);
            Set(item, "name", Get(column, "name"), a);
            Set(item, "type", Get(column["type"], "name", "unknown"), a);
            fields.PushBack(item, a);
        }
        return -1;
    });
    return fields;
}

// Generated columns are fixed by the window contract even before a driver binds its physical result.
Value WindowFields(const AggregateQuery& query, Alloc& a) {
    Value fields(rapidjson::kArrayType);
    for (const auto& col : query.columns) {
        Value item(rapidjson::kObjectType);
        Set(item, "name", col.name, a);
        const bool time = col.kind == AggregateKind::Start || col.kind == AggregateKind::End;
        Set(item, "type",
            time || col.kind == AggregateKind::Count ? "int64"
            : col.kind == AggregateKind::Status      ? "string"
            : col.kind == AggregateKind::Avg         ? "double"
                                                     : "unknown",
            a);
        if (time) Set(item, "unit", "unix_ms", a);
        if (col.kind == AggregateKind::Count) Set(item, "unit", col.field.empty() ? "rows" : "values", a);
        fields.PushBack(item, a);
    }
    return fields;
}

// Follow factory precedence without constructing an invocation.
std::string OperatorLocation(IQuerier* querier, const OperatorRef& op) {
    const auto key = op.category + "." + op.name;
    bool registered = false;
    if (auto* registry = static_cast<IOperatorRegistry*>(querier->First(IID_OPERATOR_REGISTRY)))
        registry->List([&](const char* name) { registered |= key == name; });
    if (registered) return "local";
    if (auto* bridge = static_cast<IBridge*>(querier->First(IID_BRIDGE))) {
        bridge->TraverseOperators([&](IOperator* proxy) {
            registered = proxy->Category() == op.category && proxy->Name() == op.name;
            return registered ? -1 : 0;
        });
        if (registered) return "worker";
    }
    querier->Traverse(IID_OPERATOR, [&](void* instance) {
        auto* candidate = static_cast<IOperator*>(instance);
        registered = candidate->Category() == op.category && candidate->Name() == op.name;
        return registered ? -1 : 0;
    });
    return registered ? "local" : "unknown";
}
}  // namespace

int32_t SchedulerPlugin::BuildExecutionPreview(const SqlStatement& stmt, const SourceResolveResult& sources,
                                               const PreviewBinding& binding, bool requires_async,
                                               rapidjson::Document* plan, std::string* err_rsp) {
    using namespace dataset;
    plan->SetObject();
    auto& a = plan->GetAllocator();
    plan->AddMember("requires_async", requires_async, a);
    Set(*plan, "recovery",
        binding.checkpoint   ? "需核对检查点和来源进度"
        : binding.continuous ? "需核对来源进度和未完成状态，可能存在缺口或重复"
                             : "中断后重新执行，需核对已写入的结果",
        a);
    Value stages(rapidjson::kArrayType), inputs(rapidjson::kArrayType);
    auto fail = [&](const std::string& message) {
        *err_rsp = BuildErrorJson(message);
        return error::BAD_REQUEST;
    };
    Schema schema;
    Value fields;
    const bool database = dynamic_cast<IDatabaseChannel*>(sources.channels.front());
    const bool frame = dynamic_cast<IDataFrameChannel*>(sources.channels.front());
    const bool native = database && !stmt.aggregation && !binding.transform;
    const bool block = sources.has_block_source || sources.has_stream_source || binding.transform;
    if (sources.has_block_source && sources.channels.size() != 1) return fail("块式输入只支持单一来源");
    if (native && stmt.channel_prefixes.empty()) return fail("数据库查询必须指定表");
    if (native) Set(*plan, "query_mode", "native_sql", a);
    if (stmt.aggregation) Set(*plan, "query_mode", sources.window_sink ? "stream_window" : "finite_aggregation", a);
    std::string dialect, destination, relation;
    const bool direct = native && !stmt.HasOperator() && !IsDataframeRefName(stmt.dest) &&
                        ParseDatabaseDestination(stmt.dest, &dialect, &destination, &relation) && !relation.empty();
    bool aggregate = native && stmt.grouped;
    bool projection_known = !stmt.compound_source;
    if (native)
        for (const auto& column : stmt.columns) {
            const auto projection = semantics::ParseProjection(column);
            aggregate |= !stmt.compound_source && projection.operation == "aggregate";
            projection_known &= projection.operation != "unknown" || projection.all_fields;
        }
    auto add = [&](const std::string& kind, const std::string& name, const std::string& location,
                   const std::string& materialization, std::string reason) {
        Value stage(rapidjson::kObjectType);
        Set(stage, "kind", kind, a);
        Set(stage, "name", name, a);
        Set(stage, "location", location, a);
        Set(stage, "materialization", materialization, a);
        Set(stage, "transfer", "none", a);
        if (fields.IsNull()) reason += "。字段结构未确定，需运行时提供";
        Set(stage, "reason", reason, a);
        stage.AddMember("fields", Copy(fields, a), a);
        if (kind == "source")
            stage.AddMember("inputs", Value(rapidjson::kArrayType), a);
        else {
            stage.AddMember("inputs", inputs, a);
            inputs.SetArray();
        }
        inputs.PushBack(stages.Size(), a);
        stages.PushBack(stage, a);
    };
    auto transfer = [&](const char* kind) { Set(stages[stages.Size() - 1], "transfer", kind, a); };
    for (size_t i = 0; i < sources.channels.size(); ++i) {
        auto* channel = sources.channels[i];
        schema.reset();
        if (auto* metadata = dynamic_cast<IDataFrameMetadata*>(channel)) {
            auto info = metadata->DescribeMetadata();
            if (!info.error.empty() && info.error != "METADATA_UNSUPPORTED")
                return fail("来源结构不可用：" + sources.resolved_sources[i]);
            schema = info.schema;
        }
        if (auto* stream = dynamic_cast<IBlockStreamSchema*>(channel)) schema = stream->ArrowSchema();
        fields = Fields(schema, a);
        if (dynamic_cast<IDatabaseChannel*>(channel) && !stmt.compound_source)
            fields = CatalogFields(querier_, DatabaseLocator(sources.resolved_sources[i]), a);
        const bool local = dynamic_cast<IDataFrameChannel*>(channel);
        add("source", sources.resolved_sources[i], local ? "local" : "source",
            direct     ? "batch"
            : local    ? "table"
            : database ? "unknown"
            : block    ? "batch"
                       : "unknown",
            direct     ? "按字节预算逐批读取，目标确认后继续"
            : local    ? "读取 DataFrame 快照"
            : database ? "源端读取，驱动内存占用未确定"
            : block    ? "按批提供输入"
                       : "读取方式未确定");
        if (!local && !native) transfer("detail");
    }
    if (sources.channels.size() > 1) {
        schema.reset();
        fields.SetNull();
    }
    if (!stmt.where_clause.empty()) {
        std::string location = native ? "source" : "local";
        if (frame && schema && !stmt.aggregation) {
            auto filter = DataFrameFilter::Bind(schema, stmt.where_clause);
            if (!filter.ok()) return fail("来源过滤：" + filter.status().message());
        }
        if (sources.has_block_source && !stmt.aggregation) {
            BlockSourceFilterPlan filter;
            std::string reason;
            if (BuildBlockSourceFilterPlan(sources.block_channels.front().get(), stmt, &filter, &reason))
                return fail("来源过滤：" + reason);
            if (filter.exclusive_residual != filter.shared_residual) location = "unknown";
        }
        add("filter", "WHERE", location,
            native              ? "unknown"
            : block || database ? "batch"
                                : "table",
            native                  ? "在原生查询内过滤"
            : location == "unknown" ? "过滤位置取决于实际读取方式"
                                    : "在聚合或算子前过滤");
    }
    if (frame && schema && !stmt.aggregation && !stmt.HasOperator() && !stmt.columns.empty()) {
        std::vector<std::shared_ptr<arrow::Field>> selected;
        for (const auto& column : stmt.columns) {
            auto field = schema->GetFieldByName(column);
            if (!field) return fail("来源投影缺少字段：" + column);
            selected.push_back(field);
        }
        fields = Fields(arrow::schema(selected), a);
    }
    if (native && !stmt.columns.empty()) {
        fields.SetArray();
        for (size_t i = 0; i < stmt.columns.size(); ++i) {
            const auto parsed = semantics::ParseProjection(stmt.columns[i]);
            if (parsed.operation == "unknown" || parsed.all_fields) {
                fields.SetNull();
                break;
            }
            Value item(rapidjson::kObjectType);
            auto name = stmt.column_aliases[i].empty() ? parsed.alias : stmt.column_aliases[i];
            if (name.empty())
                name =
                    parsed.function.empty() ? parsed.source_field : parsed.function + "(" + parsed.source_field + ")";
            Set(item, "name", name, a);
            Set(item, "type", "unknown", a);
            fields.PushBack(item, a);
        }
    }
    if (stmt.aggregation) {
        if (schema) {
            AggregatePlan bound;
            std::string reason;
            if (!BindAggregation(stmt.aggregation, schema, &bound, &reason)) return fail("聚合：" + reason);
            fields = Fields(bound.output, a);
        } else
            fields = WindowFields(*stmt.aggregation, a);
    }
    if (aggregate || stmt.aggregation) {
        add("aggregate", stmt.aggregation && stmt.aggregation->width_ms ? "时间窗口" : "聚合",
            native ? "source" : "local", native ? "unknown" : "state",
            native ? "数据库完成分组或统计，返回类型由驱动确定" : "按分组维护聚合状态");
    }
    if (native && stmt.having) add("filter", "HAVING", "source", "unknown", "数据库过滤汇总结果");
    if (native) transfer(aggregate ? "summary" : projection_known ? "detail" : "unknown");
    for (size_t i = 0; i < stmt.operators.size(); ++i) {
        const auto& op = stmt.operators[i];
        const auto name = op.category + "." + op.name;
        if (sources.has_block_source && i > 0) {
            CppOperatorCapabilityLease lease;
            bool ambiguous = false;
            int traversal = 0;
            if (!FindBlockTransformOperator(op.category, op.name, &lease, &ambiguous, &traversal) || ambiguous ||
                traversal)
                return fail("块算子不可用：" + name);
        } else if (sources.has_block_source && !binding.transform) {
            if (stmt.operators.size() != 1 || !FindBlockOperator(op.category, op.name))
                return fail("块算子不可用：" + name);
        } else if (!binding.transform) {
            auto* catalog = static_cast<IOperatorCatalog*>(querier_->First(IID_OPERATOR_CATALOG));
            if (!catalog || catalog->QueryStatus(op.category, op.name) != OperatorStatus::kActive)
                return fail("算子不存在或未激活：" + name);
        }
        const auto location = block ? "local" : OperatorLocation(querier_, op);
        if (location == "worker" && !native) transfer(i == 0 ? (stmt.aggregation ? "summary" : "detail") : "unknown");
        fields = Fields(i == 0 ? binding.foreground : nullptr, a);
        add("operator", name, location, block ? "batch" : "table",
            block ? "按块处理输入" : "需要完整的 DataFrame 输入");
        if (location == "worker") transfer("unknown");
        for (const auto& filter : stmt.stage_filters)
            if (filter.after_stage == i + 1)
                add("filter", "WHERE", "local", block ? "batch" : "table", "过滤算子 " + name + " 的输出");
    }
    if (!stmt.dest.empty() && !IsDataframeRefName(stmt.dest) && !native)
        transfer(stmt.aggregation ? "summary" : stmt.HasOperator() ? "unknown" : "detail");
    if (sources.window_sink && ParseDatabaseDestination(stmt.dest, &dialect, &destination, &relation) &&
        !relation.empty()) {
        add("output", stmt.dest, "output", "batch", "订阅前校验已有表，按窗口批次事务追加，重放可能重复写入");
    } else if (direct) {
        std::string reason = dialect == "clickhouse" ? "同步 INSERT 响应确认" : "按批事务提交确认";
        reason += stmt.transfer_summary ? "，仅摘要" : "，完整快照";
        add("output", stmt.dest, "output", "batch", reason + "，运行时校验表结构");
    } else {
        add("output", stmt.dest.empty() ? "工作台结果" : stmt.dest, "output", block ? "unknown" : "table",
            stmt.dest.empty() ? "返回查询结果" : "写入指定出口");
    }
    plan->AddMember("stages", stages, a);
    return error::OK;
}
}  // namespace flowsql::scheduler
