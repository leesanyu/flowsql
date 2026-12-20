// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "scheduler_transform_output.h"

#include <framework/interfaces/iblock_transform_dataframe_input.h>
#include "scheduler_plugin.h"
#include "window_recovery.h"

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <common/error_code.h>
#include <common/log.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <common/channel_dataset.hpp>
#include <common/operator_contract_observation.hpp>
#include <common/semantic_capture.hpp>
#include <common/task_result_contract.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <regex>
#include <sstream>
#include <thread>
#include <unordered_set>

#include "database_transfer.h"
#include "framework/core/channel_adapter.h"
#include "framework/core/dataframe.h"
#include "framework/core/dataframe_channel.h"
#include "framework/core/fan_in_stream_channel.h"
#include "framework/core/fan_out_stream_channel.h"
#include "framework/core/filter_planner.h"
#include "framework/core/json_error_builder.h"
#include "framework/core/packet_codec.h"
#include "framework/core/pipeline.h"
#include "framework/core/ring_stream_channel.h"
#include "framework/core/sql_aggregation.h"
#include "framework/core/sql_parser.h"
#include "framework/core/sql_text_splitter.h"
#include "framework/interfaces/iblock_stream_channel_descriptor.h"
#include "framework/interfaces/iblock_stream_factory.h"
#include "framework/interfaces/iblock_stream_manager.h"
#include "framework/interfaces/iblock_stream_operator.h"
#include "framework/interfaces/iblock_stream_reader.h"
#include "framework/interfaces/iblock_transform_source_config.h"
#include "framework/interfaces/ibridge.h"
#include "framework/interfaces/ibuiltin_registry.h"
#include "framework/interfaces/ichannel.h"
#include "framework/interfaces/ichannel_registry.h"
#include "framework/interfaces/idatabase_channel.h"
#include "framework/interfaces/idatabase_factory.h"
#include "framework/interfaces/idataframe_channel.h"
#include "framework/interfaces/ioperator.h"
#include "framework/interfaces/ioperator_catalog.h"
#include "framework/interfaces/ioperator_registry.h"
#include "framework/interfaces/istream_channel.h"
#include "framework/interfaces/istream_factory.h"
#include "framework/interfaces/istream_manager.h"
#include "scheduler_aggregation.h"
#include "scheduler_internal_utils.h"
#include "scheduler_json_codec.h"

namespace flowsql {
namespace scheduler {

rapidjson::Document SchedulerPlugin::DatabaseLocator(const std::string& source) {
    dataset::Json locator(rapidjson::kObjectType);
    auto& a = locator.GetAllocator();
    std::string type, name, table;
    if (ParseDatabaseDestination(source, &type, &name, &table) && !table.empty()) {
        dataset::Set(locator, "kind", "database_table", a);
        dataset::Set(locator, "type", type, a);
        dataset::Set(locator, "name", name, a);
        const auto dot = table.find('.');
        if (dot != std::string::npos) {
            dataset::Set(locator, (type == "postgres" || type == "postgresql") ? "schema" : "database",
                         table.substr(0, dot), a);
            table = table.substr(dot + 1);
        }
        dataset::Set(locator, "table", table, a);
    }
    return locator;
}

static std::string QueryBasis(const SqlStatement& stmt, const AggregateExecution& execution, bool database,
                              bool summary = false) {
    auto basis = task_results::Parse(R"({"scope":"final_output","description":"SQL 最终输出，阶段过滤后"})");
    auto& a = basis.GetAllocator();
    if (stmt.aggregation && (!stmt.HasOperator() || summary)) {
        if (summary) dataset::Set(basis, "scope", "aggregate_output", a);
        const auto& query = *stmt.aggregation;
        dataset::Set(basis, "description", "有限输入已读完，按过滤后的全部记录聚合", a);
        dataset::Set(basis, "query_mode", "finite_aggregation", a);
        dataset::Set(basis, "source", stmt.sources.front(), a);
        dataset::Set(basis, "execution_location", "local", a);
        if (!execution.source_sql.empty()) dataset::Set(basis, "source_sql", execution.source_sql, a);
        dataset::Set(basis, "filter", stmt.where_clause, a);
        basis.AddMember("group_by", semantics::GroupKeys(query, a), a);
        dataset::Set(basis, "completion", "input_end", a);
        if (query.width_ms) {
            dataset::Value window(rapidjson::kObjectType);
            dataset::Set(window, "time_field", query.time_field, a);
            dataset::Set(window, "unit", execution.plan.unit, a);
            window.AddMember("width_ms", query.width_ms, a);
            dataset::Set(window, "alignment", "utc_epoch", a);
            dataset::Set(window, "bounds", "[start,end)", a);
            basis.AddMember("window", window, a);
        }
    } else if (database && !stmt.HasOperator()) {
        dataset::Set(basis, "description", "数据库原生 SQL，按源库语义执行", a);
        dataset::Set(basis, "query_mode", "native_sql", a);
        dataset::Set(basis, "source", stmt.sources.front(), a);
        dataset::Set(basis, "execution_location", "source", a);
        dataset::Set(basis, "source_sql", stmt.DatabaseQuery(), a);
    }
    return dataset::Encode(basis);
}

static bool ValidateStreamDefinition(const rapidjson::Value& doc) {
    for (auto member = doc.MemberBegin(); member != doc.MemberEnd(); ++member) {
        const std::string key = member->name.GetString();
        if (key != "type" && key != "name" && key != "role" && key != "options") return false;
    }
    return doc.HasMember("type") && doc["type"].IsString() && doc["type"].GetStringLength() != 0 &&
           doc.HasMember("name") && doc["name"].IsString() && doc["name"].GetStringLength() != 0 &&
           (!doc.HasMember("role") || doc["role"].IsString()) &&
           (!doc.HasMember("options") || (doc["options"].IsObject() && !doc["options"].HasMember("role")));
}

static int ContractExecutionError(const std::string& text, const std::string& checks, std::string* response) {
    using namespace dataset;
    const auto colon = text.find(": ");
    const auto code = text.substr(0, colon);
    if (code != "CONTRACT_INCOMPATIBLE" && code != "CONTRACT_INVALID" && code != "COMPONENT_CHANGED" &&
        code != "SOURCE_CHANGED" && code != "UNAVAILABLE" && code != "NOT_FOUND" && code != "OUTPUT_SCHEMA_MISMATCH" &&
        code != "METADATA_PUBLICATION_FAILED")
        return 0;
    Json result(rapidjson::kObjectType), details;
    auto& a = result.GetAllocator();
    Value issue(rapidjson::kObjectType), detail(rapidjson::kObjectType);
    Set(issue, "code", code, a);
    Set(issue, "message", colon == std::string::npos ? text : text.substr(colon + 2), a);
    Set(issue, "field_path", "", a);
    details.Parse(checks.empty() ? "[]" : checks.c_str());
    detail.AddMember("checks", Copy(details, a), a);
    issue.AddMember("details", detail, a);
    result.AddMember("error", issue, a);
    *response = Encode(result);
    if (code == "OUTPUT_SCHEMA_MISMATCH" || code == "METADATA_PUBLICATION_FAILED") return error::INTERNAL_ERROR;
    if (code == "UNAVAILABLE") return error::UNAVAILABLE;
    if (code == "CONTRACT_INCOMPATIBLE") return error::UNPROCESSABLE_ENTITY;
    if (code == "SOURCE_CHANGED" || code == "COMPONENT_CHANGED") return error::CONFLICT;
    if (code == "NOT_FOUND") return error::NOT_FOUND;
    return error::BAD_REQUEST;
}

static std::shared_ptr<IChannel> MakeNonOwningChannelHolder(IChannel* ch) {
    if (!ch) return nullptr;
    return std::shared_ptr<IChannel>(ch, [](IChannel*) {});
}

static std::shared_ptr<IBlockStreamChannel> HoldExclusiveBlockReader(IBlockStreamReaderFactory* provider,
                                                                     IBlockStreamChannel* reader) {
    return std::shared_ptr<IBlockStreamChannel>(reader, [provider](IBlockStreamChannel* value) {
        try {
            provider->ReleaseReader(value);
        } catch (...) {
            LOG_ERROR("IBlockStreamReaderFactory::ReleaseReader threw");
        }
    });
}

int CreateExclusiveBlockReader(IQuerier* querier, const std::string& task_id, IBlockStreamChannel* legacy_source,
                               const std::string& pushed_filter_plan_json,
                               std::shared_ptr<IBlockStreamChannel>* reader_out, std::string* error) {
    if (!querier || !legacy_source || pushed_filter_plan_json.empty() || !reader_out || !error) {
        return EINVAL;
    }
    reader_out->reset();
    error->clear();

    const std::string source_category = legacy_source->Category() ? legacy_source->Category() : "";
    const std::string source_name = legacy_source->Name() ? legacy_source->Name() : "";
    BlockStreamReaderConfig config;
    config.task_id = task_id.c_str();
    config.source_category = source_category.c_str();
    config.source_name = source_name.c_str();
    config.pushed_filter_plan_json = pushed_filter_plan_json.c_str();

    std::vector<std::shared_ptr<IBlockStreamChannel>> matches;
    int route_error = 0;
    try {
        const int traverse_rc = querier->Traverse(IID_BLOCK_STREAM_READER_FACTORY, [&](void* value) -> int {
            auto* provider = static_cast<IBlockStreamReaderFactory*>(value);
            if (!provider) return 0;

            IBlockStreamChannel* reader = nullptr;
            int create_rc = 0;
            try {
                create_rc = provider->CreateReader(config, &reader);
            } catch (const std::exception& ex) {
                if (reader) {
                    HoldExclusiveBlockReader(provider, reader).reset();
                }
                *error = std::string("block stream reader factory threw: ") + ex.what();
                route_error = EFAULT;
                return -1;
            } catch (...) {
                if (reader) {
                    HoldExclusiveBlockReader(provider, reader).reset();
                }
                *error = "block stream reader factory threw an unknown exception";
                route_error = EFAULT;
                return -1;
            }

            if (create_rc == ENOTSUP && !reader) return 0;
            if (create_rc != 0 || !reader) {
                if (reader) {
                    HoldExclusiveBlockReader(provider, reader).reset();
                }
                if (create_rc == 0) {
                    *error = "block stream reader factory returned a null reader";
                    route_error = EPROTO;
                } else if (create_rc == ENOTSUP) {
                    *error = "block stream reader factory returned a reader with ENOTSUP";
                    route_error = EPROTO;
                } else {
                    *error = "block stream reader factory failed with code " + std::to_string(create_rc);
                    route_error = create_rc;
                }
                return -1;
            }

            matches.push_back(HoldExclusiveBlockReader(provider, reader));
            if (matches.size() > 1) {
                *error = "multiple block stream reader factories matched: " + source_category + "." + source_name;
                route_error = EEXIST;
                return -1;
            }
            return 0;
        });
        if (route_error != 0) return route_error;
        if (traverse_rc != 0) {
            *error = "block stream reader factory traversal failed with code " + std::to_string(traverse_rc);
            return traverse_rc;
        }
    } catch (const std::exception& ex) {
        *error = std::string("block stream reader factory traversal threw: ") + ex.what();
        return EFAULT;
    } catch (...) {
        *error = "block stream reader factory traversal threw an unknown exception";
        return EFAULT;
    }

    if (matches.empty()) return ENOTSUP;
    *reader_out = std::move(matches.front());
    return 0;
}

size_t SchedulerPlugin::TraverseBlockFactories(const std::function<int(IBlockStreamFactory*)>& visitor) const {
    if (!querier_ || !visitor) return 0;
    size_t provider_count = 0;
    querier_->Traverse(IID_BLOCK_STREAM_FACTORY, [&](void* value) -> int {
        auto* provider = static_cast<IBlockStreamFactory*>(value);
        if (!provider) return 0;
        ++provider_count;
        return visitor(provider);
    });
    return provider_count;
}

size_t SchedulerPlugin::TraverseBlockManagers(const std::function<int(IBlockStreamManager*)>& visitor) const {
    if (!querier_ || !visitor) return 0;
    size_t provider_count = 0;
    querier_->Traverse(IID_BLOCK_STREAM_MANAGER, [&](void* value) -> int {
        auto* provider = static_cast<IBlockStreamManager*>(value);
        if (!provider) return 0;
        ++provider_count;
        return visitor(provider);
    });
    return provider_count;
}

SchedulerPlugin::BlockManagerRouteResult SchedulerPlugin::RouteBlockManagers(
    const std::function<int(IBlockStreamManager*)>& operation, bool ignore_not_found) const {
    BlockManagerRouteResult result;
    if (!operation) return result;
    result.provider_count = TraverseBlockManagers([&](IBlockStreamManager* manager) -> int {
        const int rc = operation(manager);
        if (rc == ENOTSUP) return 0;
        if (ignore_not_found && rc == ENOENT) {
            ++result.not_found_count;
            return 0;
        }
        ++result.accepted_count;
        if (result.accepted_count == 1) {
            result.accepted_rc = rc;
        } else {
            result.conflict = true;
        }
        return result.conflict ? -1 : 0;
    });
    return result;
}

std::vector<IBlockStreamManager*> SchedulerPlugin::FindBlockManagerOwners(const std::string& type,
                                                                          const std::string& name) const {
    std::vector<IBlockStreamManager*> owners;
    TraverseBlockManagers([&](IBlockStreamManager* manager) -> int {
        bool owns_channel = false;
        manager->QueryChannels(
            [&](const std::string& item_type, const std::string& item_name, const std::string&, const std::string&) {
                if (ToLowerAscii(item_type) == ToLowerAscii(type) && item_name == name) owns_channel = true;
            });
        if (owns_channel) owners.push_back(manager);
        return 0;
    });
    return owners;
}

static std::shared_ptr<IStreamChannel> MakeStreamOwner(IStreamChannel* stream_ch,
                                                       const std::shared_ptr<IChannel>& owner) {
    if (!stream_ch) return nullptr;
    if (owner) {
        auto stream_owner = std::dynamic_pointer_cast<IStreamChannel>(owner);
        if (stream_owner) return stream_owner;
    }
    return std::shared_ptr<IStreamChannel>(stream_ch, [](IStreamChannel*) {});
}

void SchedulerPlugin::EnumRoutes(std::function<void(const RouteItem&)> cb) {
    cb({"POST", "/scheduler/results/query",
        [this](const auto&, const auto& req, auto& rsp) { return QueryTaskResults(req, &rsp); }});
    cb({"POST", "/semantics/operators/check",
        [this](const auto& u, const auto& req, auto& rsp) { return HandleOperatorContractCheck(u, req, rsp); }});
    // 任务执行
    cb({"POST", "/scheduler/batch/execute",
        [this](const std::string& u, const std::string& req, std::string& rsp) { return HandleExecute(u, req, rsp); }});
    cb({"POST", "/scheduler/batch/submit", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleBatchSubmit(u, req, rsp);
        }});
    cb({"POST", "/scheduler/batch/status", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleBatchStatus(u, req, rsp);
        }});
    cb({"POST", "/scheduler/batch/stop", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleBatchStop(u, req, rsp);
        }});
    cb({"POST", "/scheduler/sql/classify", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleSqlClassify(u, req, rsp);
        }});
    cb({"POST", "/scheduler/stream/execute", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleStreamExecute(u, req, rsp);
        }});
    cb({"POST", "/scheduler/stream/stop", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleStreamStop(u, req, rsp);
        }});
    cb({"POST", "/scheduler/stream/status", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleStreamStatus(u, req, rsp);
        }});
    cb({"POST", "/scheduler/stream/list", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleStreamList(u, req, rsp);
        }});
    cb({"POST", "/scheduler/runtime/graph/query",
        [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleRuntimeGraphQuery(u, req, rsp);
        }});
    // 流式通道查询（管理面最小字段）
    cb({"POST", "/channels/stream/query", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleQueryStreamChannels(u, req, rsp);
        }});
    cb({"POST", "/channels/stream/definitions/query",
        [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleQueryStreamChannelDefinitions(u, req, rsp);
        }});
    cb({"POST", "/channels/stream/add", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleAddStreamChannel(u, req, rsp);
        }});
    cb({"POST", "/channels/stream/modify", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleModifyStreamChannel(u, req, rsp);
        }});
    cb({"POST", "/channels/stream/reset", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleResetStreamChannel(u, req, rsp);
        }});
    cb({"POST", "/channels/stream/remove", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleRemoveStreamChannel(u, req, rsp);
        }});
    // 内存通道查询
    cb({"POST", "/channels/dataframe/query", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleGetChannels(u, req, rsp);
        }});
    // Python 算子刷新
    cb({"POST", "/operators/python/refresh", [this](const std::string& u, const std::string& req, std::string& rsp) {
            return HandleRefreshOperators(u, req, rsp);
        }});
}

int32_t SchedulerPlugin::HandleSqlClassify(const std::string&, const std::string& req_body, std::string& rsp) {
    rapidjson::Document doc;
    doc.Parse(req_body.c_str());
    if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("sql") || !doc["sql"].IsString()) {
        rsp = BuildErrorJson("invalid request, expected {\"sql\":\"...\"}");
        return error::BAD_REQUEST;
    }

    const auto command = ParseSqlCommand(std::string(doc["sql"].GetString(), doc["sql"].GetStringLength()));
    if (!command.error.message.empty() || command.statements.size() != 1) {
        rsp = BuildErrorJson(command.error.message.empty() ? "classification requires one statement"
                                                           : command.error.message);
        return error::BAD_REQUEST;
    }
    if (command.kind == SqlCommandKind::kExplain) {
        rsp = R"({"command_kind":"explain","task_kind":null,"requires_async":false})";
        return error::OK;
    }
    if (command.kind == SqlCommandKind::kDescribe) {
        rsp = "{\"command_kind\":\"describe\",\"task_kind\":null,\"requires_async\":false,\"target\":" +
              command.target_json + "}";
        return error::OK;
    }

    std::string task_kind;
    std::string err_rsp;
    bool requires_async = false, continuous = false;
    if (doc.HasMember("require_continuous") && !doc["require_continuous"].IsBool()) {
        rsp = BuildErrorJson("require_continuous must be a boolean");
        return error::BAD_REQUEST;
    }
    if (doc.HasMember("include_plan") && !doc["include_plan"].IsBool()) {
        rsp = BuildErrorJson("include_plan must be a boolean");
        return error::BAD_REQUEST;
    }
    const bool include_plan = doc.HasMember("include_plan") && doc["include_plan"].GetBool();
    rapidjson::Document preview;
    const bool durable = doc.HasMember("require_continuous") && doc["require_continuous"].GetBool();
    if (include_plan && durable) {
        rsp = BuildErrorJson("preview cannot request a durable binding");
        return error::BAD_REQUEST;
    }
    std::string bindings;
    const auto stmt = SqlParser().Parse(command.statements.front());
    const int32_t rc = ClassifySqlTaskKind(stmt, &task_kind, &err_rsp, &requires_async, durable ? &continuous : nullptr,
                                           durable ? &bindings : nullptr, include_plan ? &preview : nullptr);
    if (rc != error::OK) {
        rsp = err_rsp.empty() ? BuildErrorJson("sql classify failed") : err_rsp;
        return rc;
    }

    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("command_kind");
    w.String("execute");
    w.Key("task_kind");
    w.String(task_kind.c_str());
    w.Key("requires_async");
    w.Bool(requires_async);
    if (include_plan) {
        w.Key("plan");
        preview.Accept(w);
    }
    if (durable) {
        w.Key("continuous");
        w.Bool(continuous);
        w.Key("bindings");
        w.RawValue(bindings.c_str(), bindings.size(), rapidjson::kObjectType);
        if (doc.HasMember("previous_run")) {
            dataset::Json parsed, plan(rapidjson::kObjectType);
            parsed.Parse(bindings.c_str());
            const auto reason = recovery::Plan(querier_, doc["previous_run"], parsed, &plan, [&] {
                if (parsed.HasMember("active_window"))
                    return recovery::WindowPlan(querier_, doc["previous_run"], parsed, &plan,
                                                result_options_.directory);
                const auto& op = stmt.operators.front();
                CppOperatorCapabilityLease lease;
                bool ambiguous = false;
                int traversal = 0;
                const auto provider = FindBlockTransformOperator(op.category, op.name, &lease, &ambiguous, &traversal);
                if (ambiguous || traversal || !provider ||
                    provider.component.component_revision != dataset::Get(parsed["operators"][0], "component_revision"))
                    return std::string("算子不可用或修订已变化");
                return recovery::InspectOperator(querier_, provider.capability, stmt, doc["previous_run"], parsed,
                                                 &plan);
            });
            if (!reason.empty()) {
                w.Key("recovery_reason");
                w.String(reason.c_str());
            } else {
                w.Key("recovery");
                plan.Accept(w);
            }
        }
    }
    w.EndObject();
    rsp = buf.GetString();
    return error::OK;
}

int32_t SchedulerPlugin::HandleBatchSubmit(const std::string&, const std::string& req_body, std::string& rsp) {
    rapidjson::Document doc;
    doc.Parse(req_body.c_str());
    if (doc.HasParseError() || !doc.IsObject()) {
        rsp = BuildErrorJson("invalid request body");
        return error::BAD_REQUEST;
    }

    std::string runtime_task_id;
    if (doc.HasMember("runtime_task_id")) {
        if (!doc["runtime_task_id"].IsString()) {
            rsp = BuildErrorJson("runtime_task_id must be string");
            return error::BAD_REQUEST;
        }
        runtime_task_id.assign(doc["runtime_task_id"].GetString(), doc["runtime_task_id"].GetStringLength());
    }
    if (runtime_task_id.empty()) {
        runtime_task_id = "b_" + NextStreamTaskId();
    } else if (!task_results::Identifier(runtime_task_id)) {
        rsp = BuildErrorJson("invalid result execution identity");
        return error::BAD_REQUEST;
    }

    int timeout_s = 0;
    if (doc.HasMember("timeout_s")) {
        if (!doc["timeout_s"].IsInt()) {
            rsp = BuildErrorJson("timeout_s must be integer");
            return error::BAD_REQUEST;
        }
        timeout_s = doc["timeout_s"].GetInt();
        if (timeout_s < 0) {
            rsp = BuildErrorJson("timeout_s must be >= 0");
            return error::BAD_REQUEST;
        }
    }

    std::vector<std::string> sqls;
    if (doc.HasMember("sqls")) {
        if (!doc["sqls"].IsArray() || doc["sqls"].Empty()) {
            rsp = BuildErrorJson("sqls must be non-empty string array");
            return error::BAD_REQUEST;
        }
        for (const auto& it : doc["sqls"].GetArray()) {
            if (!it.IsString()) {
                rsp = BuildErrorJson("sqls must be non-empty string array");
                return error::BAD_REQUEST;
            }
            std::string sql(it.GetString(), it.GetStringLength());
            if (sql.empty()) {
                rsp = BuildErrorJson("sqls must not contain empty SQL");
                return error::BAD_REQUEST;
            }
            auto command = ParseSqlCommand(sql);
            if (!command.error.message.empty() || command.kind != SqlCommandKind::kExecute ||
                command.statements.size() != 1) {
                rsp = BuildErrorJson(command.error.message.empty() ? "batch execution accepts SELECT statements only"
                                                                   : command.error.message);
                return error::BAD_REQUEST;
            }
            sqls.push_back(std::move(command.statements.front()));
        }
    } else if (doc.HasMember("sql_text") && doc["sql_text"].IsString()) {
        auto command = ParseSqlCommand(std::string(doc["sql_text"].GetString(), doc["sql_text"].GetStringLength()));
        if (!command.error.message.empty() || command.kind != SqlCommandKind::kExecute) {
            rsp = BuildErrorJson(command.error.message.empty() ? "batch execution accepts SELECT statements only"
                                                               : "invalid sql_text: " + command.error.message);
            return error::BAD_REQUEST;
        }
        sqls = std::move(command.statements);
    } else {
        rsp = BuildErrorJson("request must contain sqls or sql_text");
        return error::BAD_REQUEST;
    }

    std::vector<SqlStatement> statements;
    statements.reserve(sqls.size());
    for (const auto& sql : sqls) {
        statements.push_back(SqlParser().Parse(sql));
        std::string task_kind;
        std::string classify_err_rsp;
        const int32_t classify_rc = ClassifySqlTaskKind(statements.back(), &task_kind, &classify_err_rsp);
        if (classify_rc != error::OK) {
            rsp = classify_err_rsp.empty() ? BuildErrorJson("sql classify failed") : classify_err_rsp;
            return classify_rc;
        }
        if (task_kind != "batch") {
            rsp = BuildErrorJson("batch submit only accepts batch SQL");
            return error::BAD_REQUEST;
        }
    }

    std::string submit_err;
    const int submit_rc = batch_runtime_.Submit(runtime_task_id, std::move(statements), timeout_s, &submit_err);
    if (submit_rc != 0) {
        if (submit_rc == EEXIST) {
            rsp = BuildErrorJson("runtime_task_id already exists: " + runtime_task_id);
            return error::CONFLICT;
        }
        rsp = BuildErrorJson("batch submit failed: " + submit_err);
        return error::INTERNAL_ERROR;
    }
    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("status");
    w.String("submitted");
    w.Key("runtime_task_id");
    w.String(runtime_task_id.c_str());
    w.Key("runtime_kind");
    w.String("batch");
    w.EndObject();
    rsp = buf.GetString();
    return error::OK;
}

int32_t SchedulerPlugin::HandleBatchStatus(const std::string&, const std::string& req_body, std::string& rsp) {
    if (!runtime_ready_.load()) {
        rsp = BuildErrorJson("scheduler runtime is unavailable");
        return error::UNAVAILABLE;
    }
    rapidjson::Document doc;
    doc.Parse(req_body.c_str());
    if (doc.HasParseError() || !doc.IsObject()) {
        rsp = BuildErrorJson("invalid request body");
        return error::BAD_REQUEST;
    }
    std::string runtime_task_id;
    if (doc.HasMember("runtime_task_id") && doc["runtime_task_id"].IsString()) {
        runtime_task_id = doc["runtime_task_id"].GetString();
    } else if (doc.HasMember("task_id") && doc["task_id"].IsString()) {
        runtime_task_id = doc["task_id"].GetString();
    }
    if (runtime_task_id.empty()) {
        rsp = BuildErrorJson("runtime_task_id is required");
        return error::BAD_REQUEST;
    }

    BatchRuntimeSnapshot snapshot;
    const int query_rc = batch_runtime_.Query(runtime_task_id, &snapshot);
    if (!runtime_ready_.load()) {
        rsp = BuildErrorJson("scheduler runtime is unavailable");
        return error::UNAVAILABLE;
    }
    if (query_rc != 0) {
        rsp = BuildErrorJson("batch runtime task not found: " + runtime_task_id);
        return error::NOT_FOUND;
    }
    const int64_t now_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    batch_runtime_.SweepFinished(now_ms, stream_runtime_retention_s_, stream_runtime_max_count_);

    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("runtime_task_id");
    w.String(snapshot.runtime_task_id.c_str());
    w.Key("runtime_kind");
    w.String("batch");
    w.Key("status");
    w.String(BatchRuntimeStatusName(snapshot.status));
    w.Key("error_code");
    w.String(snapshot.error_code.c_str());
    w.Key("error_message");
    w.String(snapshot.error_message.c_str());
    w.Key("error_stage");
    w.String(snapshot.error_stage.c_str());
    w.Key("current_sql_index");
    w.Int(snapshot.current_sql_index);
    w.Key("sql_count");
    w.Int(snapshot.sql_count);
    w.Key("timeout_s");
    w.Int(snapshot.timeout_s);
    w.Key("result_row_count");
    w.Int64(snapshot.result_row_count);
    w.Key("result_col_count");
    w.Int64(snapshot.result_col_count);
    w.Key("result_target");
    w.String(snapshot.result_target.c_str());
    // Task persists terminal checks once; running polls must not append them
    // repeatedly to the immutable execution-reference summary.
    if (IsTerminalBatchRuntimeStatus(snapshot.status) && !snapshot.contract_checks_json.empty()) {
        w.Key("contract_checks");
        w.StartArray();
        for (const auto& check : snapshot.contract_checks_json)
            w.RawValue(check.c_str(), check.size(), rapidjson::kObjectType);
        w.EndArray();
    }
    if (IsTerminalBatchRuntimeStatus(snapshot.status) && !snapshot.semantic_context_json.empty()) {
        w.Key("semantic_context");
        w.RawValue(snapshot.semantic_context_json.c_str(), snapshot.semantic_context_json.size(),
                   rapidjson::kObjectType);
        w.Key("result_columns");
        w.RawValue(snapshot.result_columns_json.c_str(), snapshot.result_columns_json.size(), rapidjson::kArrayType);
    }
    if (!snapshot.managed_result_json.empty()) {
        w.Key("managed_result");
        w.RawValue(snapshot.managed_result_json.c_str(), snapshot.managed_result_json.size(), rapidjson::kObjectType);
    }
    w.Key("created_ms");
    w.Int64(snapshot.created_ms);
    w.Key("started_ms");
    w.Int64(snapshot.started_ms);
    w.Key("last_active_ms");
    w.Int64(snapshot.last_active_ms);
    w.Key("finished_ms");
    w.Int64(snapshot.finished_ms);
    w.EndObject();
    rsp = buf.GetString();
    return error::OK;
}

int32_t SchedulerPlugin::HandleBatchStop(const std::string&, const std::string& req_body, std::string& rsp) {
    rapidjson::Document doc;
    doc.Parse(req_body.c_str());
    if (doc.HasParseError() || !doc.IsObject()) {
        rsp = BuildErrorJson("invalid request body");
        return error::BAD_REQUEST;
    }
    std::string runtime_task_id;
    if (doc.HasMember("runtime_task_id") && doc["runtime_task_id"].IsString()) {
        runtime_task_id = doc["runtime_task_id"].GetString();
    } else if (doc.HasMember("task_id") && doc["task_id"].IsString()) {
        runtime_task_id = doc["task_id"].GetString();
    }
    if (runtime_task_id.empty()) {
        rsp = BuildErrorJson("runtime_task_id is required");
        return error::BAD_REQUEST;
    }

    std::string stop_err;
    bool cancel = false;
    if (doc.HasMember("mode")) {
        if (!doc["mode"].IsString() ||
            (std::string(doc["mode"].GetString()) != "stop" && std::string(doc["mode"].GetString()) != "cancel")) {
            rsp = BuildErrorJson("mode must be stop or cancel");
            return error::BAD_REQUEST;
        }
        cancel = std::string(doc["mode"].GetString()) == "cancel";
    }
    const int stop_rc = batch_runtime_.RequestStop(runtime_task_id, &stop_err, cancel);
    if (stop_rc != 0) {
        rsp = BuildErrorJson("batch stop failed: " + stop_err);
        return stop_rc == ENOENT ? error::NOT_FOUND : error::BAD_REQUEST;
    }
    return HandleBatchStatus("", std::string("{\"runtime_task_id\":\"") + runtime_task_id + "\"}", rsp);
}

int32_t SchedulerPlugin::HandleStreamExecuteSingle(const rapidjson::Document& doc, std::string& rsp) {
    if (doc.HasMember("group_mode") || doc.HasMember("dag") || doc.HasMember("sql") || doc.HasMember("sqls") ||
        doc.HasMember("share_set_ready_timeout_s")) {
        rsp = BuildExecutionErrorJson("single execution accepts only sql_text and timeout_s",
                                      ErrorCodeId::kStreamGroupSqlTextInvalid, ErrorStageId::kRequest);
        return error::BAD_REQUEST;
    }
    if (!doc.HasMember("sql_text") || !doc["sql_text"].IsString()) {
        rsp = BuildExecutionErrorJson("invalid request, expected {\"sql_text\":\"...\"}",
                                      ErrorCodeId::kStreamGroupSqlTextInvalid, ErrorStageId::kRequest);
        return error::BAD_REQUEST;
    }
    auto command = ParseSqlCommand(std::string(doc["sql_text"].GetString(), doc["sql_text"].GetStringLength()));
    auto& sqls = command.statements;
    auto& split_err = command.error;
    if (!split_err.message.empty() || command.kind != SqlCommandKind::kExecute) {
        std::string err = "invalid sql_text";
        if (!split_err.message.empty()) {
            err += ": " + split_err.message;
        }
        rsp = BuildExecutionErrorWithSqlIndexJson(err, ErrorCodeId::kStreamGroupSqlTextInvalid, ErrorStageId::kRequest,
                                                  split_err.statement_index);
        return error::BAD_REQUEST;
    }
    if (sqls.size() != 1) {
        rsp = BuildExecutionErrorJson("single execution requires exactly one SQL statement",
                                      ErrorCodeId::kStreamGroupSqlTextInvalid, ErrorStageId::kRequest);
        return error::BAD_REQUEST;
    }

    SqlParser parser;
    SqlStatement stmt = parser.Parse(sqls.front());
    if (!stmt.error.empty()) {
        rsp = BuildExecutionErrorJson(stmt.error, ErrorCodeId::kStreamGroupSqlTextInvalid, ErrorStageId::kParse);
        return error::BAD_REQUEST;
    }
    if (stmt.sources.empty()) {
        rsp = BuildExecutionErrorJson("source channel not found", ErrorCodeId::kStreamGroupSqlTextInvalid,
                                      ErrorStageId::kParse);
        return error::BAD_REQUEST;
    }
    std::string runtime_id;
    if (doc.HasMember("runtime_task_id")) {
        if (!doc["runtime_task_id"].IsString()) {
            rsp = BuildErrorJson("runtime_task_id must be a string");
            return error::BAD_REQUEST;
        }
        runtime_id.assign(doc["runtime_task_id"].GetString(), doc["runtime_task_id"].GetStringLength());
        if (runtime_id.empty() || runtime_id.size() > 128 ||
            !std::all_of(runtime_id.begin(), runtime_id.end(),
                         [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-' || c == '.'; })) {
            rsp = BuildErrorJson("invalid runtime_task_id");
            return error::BAD_REQUEST;
        }
    }
    return ExecuteStreamTask(stmt, rsp, "", false, runtime_id);
}

int32_t SchedulerPlugin::HandleStreamExecute(const std::string&, const std::string& req_body, std::string& rsp) {
    rapidjson::Document doc;
    doc.Parse(req_body.c_str());
    if (doc.HasParseError() || !doc.IsObject()) {
        rsp = BuildExecutionErrorJson("invalid request body", ErrorCodeId::kStreamGroupSqlTextInvalid,
                                      ErrorStageId::kRequest);
        return error::BAD_REQUEST;
    }
    if (doc.HasMember("task_id")) {
        rsp = BuildExecutionErrorJson("external task_id is not allowed", ErrorCodeId::kStreamGroupSqlTextInvalid,
                                      ErrorStageId::kRequest);
        return error::BAD_REQUEST;
    }

    std::string execution_kind = "single";
    if (doc.HasMember("execution_kind")) {
        if (!doc["execution_kind"].IsString()) {
            rsp = BuildExecutionErrorJson("execution_kind must be string", ErrorCodeId::kStreamGroupSqlTextInvalid,
                                          ErrorStageId::kRequest);
            return error::BAD_REQUEST;
        }
        execution_kind = ToLowerAscii(doc["execution_kind"].GetString());
    }

    if (execution_kind == "single") {
        return HandleStreamExecuteSingle(doc, rsp);
    }
    if (execution_kind == "group") {
        return HandleStreamExecuteGroup(doc, rsp);
    }

    rsp = BuildExecutionErrorJson("unsupported execution_kind: " + execution_kind,
                                  ErrorCodeId::kStreamGroupSqlTextInvalid, ErrorStageId::kRequest);
    return error::BAD_REQUEST;
}

int32_t SchedulerPlugin::HandleStreamStop(const std::string&, const std::string& req, std::string& rsp) {
    SweepFinishedTaskLeases();
    SweepRuntimeRetainedObjects();
    rapidjson::Document doc;
    doc.Parse(req.c_str());
    if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("task_id") || !doc["task_id"].IsString()) {
        rsp = BuildErrorJson("invalid request, expected {\"task_id\":\"...\"}");
        return error::BAD_REQUEST;
    }
    const std::string task_id = doc["task_id"].GetString();
    {
        std::lock_guard<std::mutex> lock(stream_group_nodes_mu_);
        if (stream_group_node_owners_.find(task_id) != stream_group_node_owners_.end()) {
            rsp = BuildErrorJson("group node runtime_task_id is internal; use group task_id");
            return error::BAD_REQUEST;
        }
    }

    std::shared_ptr<StreamTaskGroup> group;
    {
        std::lock_guard<std::mutex> lock(stream_task_groups_mu_);
        auto it = stream_task_groups_.find(task_id);
        if (it != stream_task_groups_.end()) {
            group = it->second;
        }
    }
    if (group) {
        group->RequestStop();
        group->Join();
        StreamGroupSnapshot snapshot = group->Snapshot();
        TouchRuntimeAccess(task_id);
        if (IsTerminalStreamGroupStatus(snapshot.status)) {
            MarkRuntimeTerminal(task_id, "group");
        }
        const auto node_sources = QueryGroupNodeResolvedSources(task_id);
        const auto share_sets = QueryGroupShareSetSnapshots(task_id);
        CleanupGroupRuntimeResources(task_id, &snapshot);
        rapidjson::StringBuffer buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(buf);
        WriteGroupSnapshotJson(&w, snapshot, &share_sets, node_sources.empty() ? nullptr : &node_sources);
        rsp = buf.GetString();
        SweepRuntimeRetainedObjects();
        return error::OK;
    }

    std::shared_ptr<StreamTask> task;
    {
        std::lock_guard<std::mutex> lock(stream_tasks_mu_);
        auto it = stream_tasks_.find(task_id);
        if (it == stream_tasks_.end()) {
            rsp = BuildErrorJson("stream task not found: " + task_id);
            return error::NOT_FOUND;
        }
        task = it->second;
    }

    task->RequestStop();
    task->Join();
    ReleaseStreamTaskLeases(task_id);
    TouchRuntimeAccess(task_id);
    MarkRuntimeTerminal(task_id, "single");

    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    WriteTaskSnapshotJson(&w, task->Snapshot(), nullptr);
    rsp = buf.GetString();
    SweepRuntimeRetainedObjects();
    return error::OK;
}

int32_t SchedulerPlugin::HandleStreamStatus(const std::string&, const std::string& req, std::string& rsp) {
    if (!runtime_ready_.load()) {
        rsp = BuildErrorJson("scheduler runtime is unavailable");
        return error::UNAVAILABLE;
    }
    SweepFinishedTaskLeases();
    SweepRuntimeRetainedObjects();
    rapidjson::Document doc;
    doc.Parse(req.c_str());
    if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("task_id") || !doc["task_id"].IsString()) {
        rsp = BuildErrorJson("invalid request, expected {\"task_id\":\"...\"}");
        return error::BAD_REQUEST;
    }
    const std::string task_id = doc["task_id"].GetString();
    {
        std::lock_guard<std::mutex> lock(stream_group_nodes_mu_);
        if (stream_group_node_owners_.find(task_id) != stream_group_node_owners_.end()) {
            rsp = BuildErrorJson("group node runtime_task_id is internal; use group task_id");
            return error::BAD_REQUEST;
        }
    }

    std::shared_ptr<StreamTaskGroup> group;
    {
        std::lock_guard<std::mutex> lock(stream_task_groups_mu_);
        auto it = stream_task_groups_.find(task_id);
        if (it != stream_task_groups_.end()) {
            group = it->second;
        }
    }
    if (group) {
        StreamGroupSnapshot snapshot = group->Snapshot();
        if (!runtime_ready_.load()) {
            rsp = BuildErrorJson("scheduler runtime is unavailable");
            return error::UNAVAILABLE;
        }
        TouchRuntimeAccess(task_id);
        if (IsTerminalStreamGroupStatus(snapshot.status)) {
            MarkRuntimeTerminal(task_id, "group");
        }
        const auto node_sources = QueryGroupNodeResolvedSources(task_id);
        const auto share_sets = QueryGroupShareSetSnapshots(task_id);
        if (IsTerminalStreamGroupStatus(snapshot.status)) {
            CleanupGroupRuntimeResources(task_id, &snapshot);
        }
        rapidjson::StringBuffer buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(buf);
        WriteGroupSnapshotJson(&w, snapshot, &share_sets, node_sources.empty() ? nullptr : &node_sources);
        rsp = buf.GetString();
        SweepRuntimeRetainedObjects();
        return error::OK;
    }

    std::shared_ptr<StreamTask> task;
    {
        std::lock_guard<std::mutex> lock(stream_tasks_mu_);
        auto it = stream_tasks_.find(task_id);
        if (it == stream_tasks_.end()) {
            if (!runtime_ready_.load() || stream_submitting_.count(task_id)) {
                rsp = BuildErrorJson("stream status is not yet available: " + task_id);
                return error::UNAVAILABLE;
            }
            rsp = BuildErrorJson("stream task not found: " + task_id);
            return error::NOT_FOUND;
        }
        task = it->second;
    }

    TaskSnapshot snapshot = task->Snapshot();
    if (!runtime_ready_.load()) {
        rsp = BuildErrorJson("scheduler runtime is unavailable");
        return error::UNAVAILABLE;
    }
    TouchRuntimeAccess(task_id);
    if (IsTerminalStreamTaskStatus(snapshot.status)) {
        MarkRuntimeTerminal(task_id, "single");
        ReleaseStreamTaskLeases(task_id);
    }

    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    SharedHubSnapshot shared_hub_snapshot;
    SharedHubSnapshot* shared_hub_ptr = nullptr;
    if (QueryRuntimeSharedHubSnapshot(task_id, &shared_hub_snapshot) == 0) {
        shared_hub_ptr = &shared_hub_snapshot;
    }
    WriteTaskSnapshotJson(&w, snapshot, shared_hub_ptr);
    rsp = buf.GetString();
    SweepRuntimeRetainedObjects();
    return error::OK;
}

int32_t SchedulerPlugin::HandleStreamList(const std::string&, const std::string&, std::string& rsp) {
    SweepFinishedTaskLeases();
    SweepRuntimeRetainedObjects();
    std::vector<TaskSnapshot> snapshots;
    std::vector<StreamGroupSnapshot> group_snapshots;
    std::vector<std::string> terminal_tasks;
    std::unordered_set<std::string> internal_node_ids;
    {
        std::lock_guard<std::mutex> lock(stream_group_nodes_mu_);
        internal_node_ids.reserve(stream_group_node_owners_.size());
        for (const auto& kv : stream_group_node_owners_) {
            internal_node_ids.insert(kv.first);
        }
    }
    {
        std::lock_guard<std::mutex> lock(stream_tasks_mu_);
        snapshots.reserve(stream_tasks_.size());
        for (const auto& kv : stream_tasks_) {
            if (internal_node_ids.count(kv.first) > 0) continue;
            if (!kv.second) continue;
            TaskSnapshot s = kv.second->Snapshot();
            TouchRuntimeAccess(kv.first);
            if (IsTerminalStreamTaskStatus(s.status)) {
                terminal_tasks.push_back(kv.first);
                MarkRuntimeTerminal(kv.first, "single");
            }
            snapshots.push_back(std::move(s));
        }
    }
    {
        std::lock_guard<std::mutex> lock(stream_task_groups_mu_);
        group_snapshots.reserve(stream_task_groups_.size());
        for (const auto& kv : stream_task_groups_) {
            if (!kv.second) continue;
            StreamGroupSnapshot s = kv.second->Snapshot();
            TouchRuntimeAccess(kv.first);
            if (IsTerminalStreamGroupStatus(s.status)) {
                MarkRuntimeTerminal(kv.first, "group");
                for (const auto& node : s.nodes) {
                    terminal_tasks.push_back(node.runtime_task_id);
                }
            }
            group_snapshots.push_back(std::move(s));
        }
    }
    for (const auto& task_id : terminal_tasks) {
        ReleaseStreamTaskLeases(task_id);
    }

    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("tasks");
    w.StartArray();
    for (const auto& s : snapshots) {
        SharedHubSnapshot shared_hub_snapshot;
        SharedHubSnapshot* shared_hub_ptr = nullptr;
        if (QueryRuntimeSharedHubSnapshot(s.task_id, &shared_hub_snapshot) == 0) {
            shared_hub_ptr = &shared_hub_snapshot;
        }
        WriteTaskSnapshotJson(&w, s, shared_hub_ptr);
    }
    for (const auto& s : group_snapshots) {
        const auto node_sources = QueryGroupNodeResolvedSources(s.task_id);
        const auto share_sets = QueryGroupShareSetSnapshots(s.task_id);
        if (IsTerminalStreamGroupStatus(s.status)) {
            CleanupGroupRuntimeResources(s.task_id, &s);
        }
        WriteGroupSnapshotJson(&w, s, &share_sets, node_sources.empty() ? nullptr : &node_sources);
    }
    w.EndArray();
    w.EndObject();
    rsp = buf.GetString();
    SweepRuntimeRetainedObjects();
    return error::OK;
}

// 逻辑链：
// 1) 解析并校验 SQL，请求路由先区分 stream/batch 源类型；
// 2) batch 路径解析算子链并绑定 source/sink；
// 3) 执行纯传输或算子链执行，统一抽取错误阶段并返回标准错误结构；
// 4) INTO dataframe.<name> 场景写回注册中心并组织最终响应。
int32_t SchedulerPlugin::HandleExecute(const std::string&, const std::string& req_body, std::string& rsp) {
    rapidjson::Document doc;
    doc.Parse(req_body.c_str());
    if (doc.HasParseError() || !doc.HasMember("sql") || !doc["sql"].IsString()) {
        rsp = BuildErrorJson("invalid request, expected {\"sql\":\"...\"}");
        return error::BAD_REQUEST;
    }
    const std::string sql_text(doc["sql"].GetString(), doc["sql"].GetStringLength());
    const auto command = ParseSqlCommand(sql_text);
    if (!command.error.message.empty() || command.kind != SqlCommandKind::kExecute || command.statements.size() != 1) {
        rsp = BuildErrorJson(command.error.message.empty() ? "execution requires one SELECT statement"
                                                           : command.error.message);
        return error::BAD_REQUEST;
    }

    static constexpr size_t kMaxSqlLength = 64 * 1024;
    if (sql_text.size() > kMaxSqlLength) {
        rsp = BuildErrorJson("SQL too long (max 64KB)");
        return error::BAD_REQUEST;
    }

    const auto execution_id = dataset::Get(doc, "execution_id");
    if ((doc.HasMember("execution_id") && !task_results::Identifier(execution_id)) ||
        (doc.HasMember("statement_index") && !doc["statement_index"].IsUint())) {
        rsp = BuildErrorJson("invalid result execution identity");
        return error::BAD_REQUEST;
    }
    const uint32_t statement_index = doc.HasMember("statement_index") ? doc["statement_index"].GetUint() : 0;
    return ExecuteStatement(SqlParser().Parse(command.statements.front()), execution_id, statement_index, rsp);
}

int32_t SchedulerPlugin::ExecuteStatement(const SqlStatement& stmt, const std::string& execution_id,
                                          uint32_t statement_index, std::string& rsp) {
    auto* ch_registry = querier_ ? static_cast<IChannelRegistry*>(querier_->First(IID_CHANNEL_REGISTRY)) : nullptr;
    const bool capture_result = !execution_id.empty();
    const auto attach_results = [&](std::string* response) {
        if (!capture_result) return;
        dataset::Json result, query(rapidjson::kObjectType), listing;
        result.Parse(response->c_str());
        dataset::Set(query, "execution_id", execution_id, query.GetAllocator());
        std::string saved;
        if (Query("list", dataset::Encode(query), &saved) == 0 && result.IsObject()) {
            listing.Parse(saved.c_str());
            dataset::Set(result, "results", dataset::Copy(listing["results"], result.GetAllocator()),
                         result.GetAllocator());
            *response = dataset::Encode(result);
        }
    };

    if (!stmt.error.empty()) {
        rsp = BuildErrorJson(stmt.error);
        return error::BAD_REQUEST;
    }

    if (stmt.sources.empty()) {
        rsp = BuildErrorJson("source channel not found");
        return error::BAD_REQUEST;
    }

    SourceResolveResult source_resolved;
    std::string source_err_rsp;
    const int32_t source_rc = ResolveSourceBindings(stmt, &source_resolved, &source_err_rsp);
    if (source_rc != error::OK) {
        rsp = source_err_rsp.empty() ? BuildErrorJson("source resolve failed") : source_err_rsp;
        return source_rc;
    }
    recovery::Execution durable(querier_);
    if (durable.status != 0 && durable.status != error::NOT_FOUND) {
        rsp = BuildErrorJson("运行身份核对失败");
        return error::INTERNAL_ERROR;
    }
    if (durable.Durable()) {
        std::string kind, bindings;
        bool continuous = false;
        if (ClassifySqlTaskKind(stmt, &kind, &source_err_rsp, nullptr, &continuous, &bindings) != 0 ||
            bindings != durable.run.bindings) {
            rsp = BuildExecutionErrorJson("来源、算子或出口已变化", "RECOVERY_BINDING_CHANGED", "source_resolve");
            return error::CONFLICT;
        }
    }
    const bool stream_window = source_resolved.window_sink != nullptr;
    if (stream_window && !SchedulerBatchRuntime::CurrentControl()) {
        rsp = BuildExecutionErrorJson("ASYNC_EXECUTION_REQUIRED", "ASYNC_EXECUTION_REQUIRED", "request");
        return error::BAD_REQUEST;
    }
    if (stream_window)
        return ExecuteResultSink(source_resolved.channels.front(), stmt, {}, source_resolved.window_sink, rsp);
    if (stmt.dest.rfind("kafka.", 0) == 0) {
        bool handled = false;
        const auto packet_rc = TryExecutePacketSink(source_resolved, stmt, rsp, &handled);
        if (handled) return packet_rc;
    }
    if (source_resolved.has_stream_source && source_resolved.has_non_stream_source) {
        rsp = BuildErrorJson("mixed stream and non-stream sources are not supported");
        return error::BAD_REQUEST;
    }
    if (source_resolved.has_block_source && source_resolved.has_stream_source) {
        rsp = BuildErrorJson("mixed block and stream sources are not supported");
        return error::BAD_REQUEST;
    }
    if (source_resolved.has_block_source && source_resolved.has_non_stream_source) {
        rsp = BuildErrorJson("mixed block and batch sources are not supported");
        return error::BAD_REQUEST;
    }
    if (source_resolved.has_stream_source) {
        if (stmt.dest.rfind("kafka.", 0) == 0) {
            rsp = BuildExecutionErrorJson("SINK_SOURCE_UNSUPPORTED", "SINK_SOURCE_UNSUPPORTED", "sink_resolve");
            return error::BAD_REQUEST;
        }
        return ExecuteStreamTask(stmt, rsp);
    }

    std::vector<IChannel*> input_channels = source_resolved.channels;

    std::vector<std::shared_ptr<IOperator>> op_holders;
    std::vector<IOperator*> op_chain;
    std::vector<OperatorRef> parsed_ops = stmt.operators;
    std::unique_ptr<void, std::function<void(void*)>> block_lease_guard(nullptr, [](void*) {});
    std::shared_ptr<IBlockStreamChannel> exclusive_block_reader;
    std::shared_ptr<const BoundFilterExpr> block_source_residual;
    if (source_resolved.has_block_source) {
        if (source_resolved.block_channels.size() != 1) {
            rsp = BuildErrorJson("block stream source currently supports one source");
            return error::BAD_REQUEST;
        }
        const std::string block_runtime_id =
            durable.Durable() ? SchedulerBatchRuntime::CurrentExecutionId() : NextStreamTaskId();
        BlockSourceFilterPlan source_filter_plan;
        std::string source_plan_error;
        const int source_plan_rc = BuildBlockSourceFilterPlan(source_resolved.block_channels.front().get(), stmt,
                                                              &source_filter_plan, &source_plan_error);
        if (source_plan_rc != 0) {
            rsp = BuildExecutionErrorJson(
                source_plan_error.empty() ? "block source filter planning failed" : source_plan_error,
                source_plan_rc == EINVAL ? ErrorCodeId::kSqlTextInvalid : ErrorCodeId::kOpExecFail,
                ErrorStageId::kCapabilityCheck);
            return source_plan_rc == EINVAL ? error::BAD_REQUEST : error::INTERNAL_ERROR;
        }
        std::string reader_error;
        const int reader_rc = CreateExclusiveBlockReader(
            querier_, block_runtime_id, source_resolved.block_channels.front().get(),
            source_filter_plan.pushed_filter_plan_json, &exclusive_block_reader, &reader_error);
        if (reader_rc == 0) {
            if (durable.CaptureOpened()) {
                rsp = BuildErrorJson("无法登记实际采集起点");
                return error::INTERNAL_ERROR;
            }
            block_source_residual = std::move(source_filter_plan.exclusive_residual);
            source_resolved.block_channels.front() = exclusive_block_reader;
            input_channels.front() = exclusive_block_reader.get();
        } else if (reader_rc == ENOTSUP) {
            block_source_residual = std::move(source_filter_plan.shared_residual);
            std::string conflict_key;
            bool blocked_by_mutation = false;
            const int lease_rc = TryAcquireStreamTaskLeases(block_runtime_id, source_resolved.source_keys, {},
                                                            &conflict_key, &blocked_by_mutation);
            if (lease_rc != 0) {
                rsp = BuildExecutionErrorJson(
                    blocked_by_mutation ? "block source is being modified: " + conflict_key
                                        : "block source is in use: " + conflict_key,
                    blocked_by_mutation ? ErrorCodeId::kStreamChannelMutating : ErrorCodeId::kStreamSourceInUse,
                    ErrorStageId::kLease);
                return error::CONFLICT;
            }
            block_lease_guard = std::unique_ptr<void, std::function<void(void*)>>(
                reinterpret_cast<void*>(1),
                [this, block_runtime_id](void*) { ReleaseStreamTaskLeases(block_runtime_id); });
        } else {
            if (durable.TemporaryOpenFailure(reader_rc)) {
                rsp = BuildExecutionErrorJson("采集来源暂时不可用", "SOURCE_TEMPORARY_UNAVAILABLE", "source_open");
                return error::UNAVAILABLE;
            }
            rsp = BuildExecutionErrorJson(reader_error.empty() ? "block stream reader factory failed" : reader_error,
                                          ErrorCodeId::kOpExecFail, ErrorStageId::kCapabilityCheck);
            return reader_rc == EEXIST ? error::CONFLICT : error::INTERNAL_ERROR;
        }
    }
    if (stmt.dest.rfind("kafka.", 0) == 0) {
        if (input_channels.size() != 1) {
            rsp = BuildExecutionErrorJson("SINK_SOURCE_UNSUPPORTED", "SINK_SOURCE_UNSUPPORTED", "sink_resolve");
            return error::BAD_REQUEST;
        }
        return ExecuteResultSink(input_channels.front(), stmt, block_source_residual, nullptr, rsp);
    }
    std::string input_database_category, input_database_name, input_database_relation;
    const bool database_block_candidate =
        source_resolved.channels.size() == 1 &&
        dynamic_cast<IDatabaseChannel*>(source_resolved.channels.front()) != nullptr &&
        ParseDatabaseDestination(stmt.sources.front(), &input_database_category, &input_database_name,
                                 &input_database_relation);

    const bool dataframe_block_candidate =
        source_resolved.channels.size() == 1 &&
        dynamic_cast<IDataFrameChannel*>(source_resolved.channels.front()) != nullptr;
    if ((source_resolved.has_block_source || database_block_candidate || dataframe_block_candidate) &&
        !parsed_ops.empty()) {
        std::vector<BlockTransformProviderRef> transform_providers;
        std::vector<CppOperatorCapabilityLease> transform_provider_leases;
        transform_providers.reserve(parsed_ops.size());
        transform_provider_leases.reserve(parsed_ops.size());
        size_t transform_matches = 0;
        for (const auto& op_ref : parsed_ops) {
            bool transform_ambiguous = false;
            int transform_traverse_error = 0;
            CppOperatorCapabilityLease dynamic_lease;
            BlockTransformProviderRef transform_provider = FindBlockTransformOperator(
                op_ref.category, op_ref.name, &dynamic_lease, &transform_ambiguous, &transform_traverse_error);
            if (transform_traverse_error != 0) {
                rsp = BuildExecutionErrorJson(
                    "block transform operator discovery failed with code " + std::to_string(transform_traverse_error),
                    ErrorCodeId::kOpExecFail, ErrorStageId::kCapabilityCheck);
                return error::INTERNAL_ERROR;
            }
            if (transform_ambiguous) {
                rsp = BuildErrorJson("multiple block transform operators matched: " + op_ref.category + "." +
                                     op_ref.name);
                return error::CONFLICT;
            }
            if (stmt.aggregation && transform_provider) {
                rsp = BuildExecutionErrorJson(
                    "aggregate requires a finite table operator: " + op_ref.category + "." + op_ref.name,
                    "CONTRACT_INCOMPATIBLE", "aggregate_bind");
                return error::BAD_REQUEST;
            }
            if (database_block_candidate && !input_database_relation.empty() &&
                (!transform_provider.capability ||
                 !dynamic_cast<IBlockTransformSourceConfigProvider*>(transform_provider.capability)))
                transform_provider = {};
            if (dataframe_block_candidate) {
                auto* capability =
                    transform_provider.capability
                        ? dynamic_cast<IBlockTransformDataFrameInputProvider*>(transform_provider.capability)
                        : nullptr;
                if (!capability || !capability->SupportsDataFrameInput()) transform_provider = {};
            }
            transform_providers.push_back(transform_provider);
            transform_provider_leases.push_back(std::move(dynamic_lease));
            if (transform_provider) ++transform_matches;
        }
        if (transform_matches != parsed_ops.size() &&
            (transform_matches != 0 || (source_resolved.has_block_source && parsed_ops.size() > 1))) {
            for (size_t i = 0; i < transform_providers.size(); ++i) {
                if (transform_providers[i]) continue;
                rsp = BuildErrorJson("block transform operator not found: " + parsed_ops[i].category + "." +
                                     parsed_ops[i].name);
                return error::NOT_FOUND;
            }
        }
        if (transform_matches == parsed_ops.size()) {
            std::shared_ptr<IDataFrameChannel> dataframe_input_source;
            if (dataframe_block_candidate) {
                if (!ValidSnapshotTransform(stmt)) {
                    rsp = BuildErrorJson(
                        "DataFrame block input requires one BlockTransform operator, SELECT *, and no WHERE");
                    return error::BAD_REQUEST;
                }
                for (const auto& holder : source_resolved.channel_holders)
                    if (holder.get() == source_resolved.channels.front())
                        dataframe_input_source = std::dynamic_pointer_cast<IDataFrameChannel>(holder);
                if (!dataframe_input_source || !dataframe_input_source->IsOpened()) {
                    rsp = BuildErrorJson("DataFrame source lease unavailable");
                    return error::UNAVAILABLE;
                }
            }
            std::shared_ptr<IDatabaseChannel> database_input_source;
            if (database_block_candidate) {
                std::string category, name, relation;
                if (!ValidSnapshotTransform(stmt) ||
                    !ParseDatabaseDestination(stmt.sources.front(), &category, &name, &relation)) {
                    rsp = BuildErrorJson(
                        "database block input requires one BlockTransform operator, SELECT *, and no WHERE");
                    return error::BAD_REQUEST;
                }
                auto* leases = querier_ ? static_cast<IDatabaseChannelLeaseProvider*>(
                                              querier_->First(IID_DATABASE_CHANNEL_LEASE_PROVIDER))
                                        : nullptr;
                database_input_source = leases ? leases->AcquireChannel(category.c_str(), name.c_str()) : nullptr;
                if (!database_input_source || !database_input_source->IsOpened() ||
                    !database_input_source->IsConnected()) {
                    rsp = BuildErrorJson("database source lease unavailable");
                    return error::UNAVAILABLE;
                }
            }

            TransformDestination destination;
            const int target_rc = destination.Resolve(querier_, transform_providers.front().capability, stmt, &rsp);
            if (target_rc != error::OK) return target_rc;
            const bool managed_result = bool(destination.database);
            BlockTransformManagedSinkBinding managed_binding;
            if (managed_result) {
                managed_binding.sink_channel = destination.database.get();
                managed_binding.target = stmt.dest.c_str();
                managed_binding.category = destination.category.c_str();
                managed_binding.name = destination.name.c_str();
                managed_binding.relation = destination.relation.c_str();
            }
            if (!stmt.dest.empty() && !managed_result && !ch_registry) {
                rsp = BuildErrorJson("channel registry unavailable");
                return error::INTERNAL_ERROR;
            }

            const bool named_result = !stmt.dest.empty() && !managed_result;
            const std::string dataframe_name = named_result ? DataframeNamePart(stmt.dest) : std::string("sink");
            std::shared_ptr<DataFrameChannel> dataframe_sink;
            if (!managed_result)
                dataframe_sink =
                    std::make_shared<DataFrameChannel>(named_result ? "dataframe" : "_temp", dataframe_name);
            if (dataframe_sink && dataframe_sink->Open() != 0) {
                rsp = BuildErrorJson("failed to open block transform DataFrame sink");
                return error::INTERNAL_ERROR;
            }

            int64_t rows = 0;
            std::string transform_error, contract_checks;
            std::string managed_result_json;
            BlockExecutionTerminal transform_terminal = BlockExecutionTerminal::kFailed;
            int transform_rc = 0;
            try {
                transform_rc = ExecuteBlockTransformPipeline(
                    (database_block_candidate || dataframe_block_candidate)
                        ? nullptr
                        : source_resolved.block_channels.front().get(),
                    transform_providers, dataframe_sink.get(), managed_result ? &managed_binding : nullptr, stmt,
                    block_source_residual, &transform_terminal, &rows, &managed_result_json, &transform_error,
                    std::move(database_input_source), std::move(dataframe_input_source), &contract_checks);
            } catch (const std::exception& ex) {
                transform_error = std::string("block transform execution threw: ") + ex.what();
                transform_rc = EFAULT;
            } catch (...) {
                transform_error = "block transform execution threw an unknown exception";
                transform_rc = EFAULT;
            }
            if (transform_terminal == BlockExecutionTerminal::kFailed ||
                (transform_terminal != BlockExecutionTerminal::kCancelled && transform_rc != 0)) {
                const int contract_rc = ContractExecutionError(transform_error, contract_checks, &rsp);
                if (contract_rc) return contract_rc;
                rsp = BuildExecutionErrorJson(
                    transform_error.empty() ? "block transform execution failed" : transform_error,
                    transform_rc == EINVAL ? ErrorCodeId::kSqlTextInvalid : ErrorCodeId::kOpExecFail,
                    transform_rc == EINVAL ? ErrorStageId::kCapabilityCheck : ErrorStageId::kExecute);
                if (!managed_result_json.empty()) {
                    rapidjson::Document summary;
                    summary.Parse(managed_result_json.c_str());
                    if (!summary.HasParseError() && summary.IsObject() &&
                        (managed_result || summary.HasMember("model_output") || summary.HasMember("results_output"))) {
                        rapidjson::Document failure;
                        failure.Parse(rsp.c_str());
                        if (!failure.HasParseError() && failure.IsObject()) {
                            rapidjson::Value copied(summary, failure.GetAllocator());
                            failure.AddMember("result", copied, failure.GetAllocator());
                            rapidjson::StringBuffer buffer;
                            rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
                            failure.Accept(writer);
                            rsp = buffer.GetString();
                        }
                    }
                }
                return transform_rc == EINVAL ? error::BAD_REQUEST : error::INTERNAL_ERROR;
            }

            rapidjson::Document managed_summary;
            if (managed_result) {
                managed_summary.Parse(managed_result_json.c_str());
                if (managed_summary.HasParseError() || !managed_summary.IsObject() ||
                    !managed_summary.HasMember("rows_written") || !managed_summary["rows_written"].IsInt64()) {
                    rsp = BuildExecutionErrorJson("managed block transform returned no valid run summary",
                                                  ErrorCodeId::kOpExecFail, ErrorStageId::kExecute);
                    return error::INTERNAL_ERROR;
                }
                rows = managed_summary["rows_written"].GetInt64();
            }

            if (named_result && !destination.result_output) {
                if (ch_registry->Get(dataframe_name.c_str())) {
                    (void)ch_registry->Unregister(dataframe_name.c_str());
                }
                if (ch_registry->Register(dataframe_name.c_str(), std::static_pointer_cast<IChannel>(dataframe_sink)) !=
                    0) {
                    rsp = BuildErrorJson("failed to register dataframe channel: " + dataframe_name);
                    return error::INTERNAL_ERROR;
                }
            }

            if (named_result) {
                DataSemanticsError issue;
                if (contracts::BindNamedOutput(querier_, dataframe_name, &contract_checks, &issue, "", stmt.columns)) {
                    return ContractExecutionError(issue.code + ": " + issue.message, contract_checks, &rsp);
                }
            }
            const char* status = "completed";
            if (transform_terminal == BlockExecutionTerminal::kStopped) {
                status = "stopped";
            } else if (transform_terminal == BlockExecutionTerminal::kCancelled) {
                status = "cancelled";
            }
            DataFrame result;
            std::string result_json = "[]";
            if (!named_result && dataframe_sink && dataframe_sink->Read(&result) == 0 && result.RowCount() > 0) {
                result_json = result.ToJson();
            }
            rapidjson::StringBuffer transform_buf;
            rapidjson::Writer<rapidjson::StringBuffer> transform_writer(transform_buf);
            transform_writer.StartObject();
            if (named_result && dataframe_sink) {
                DataFrame output_frame;
                if (dataframe_sink->Read(&output_frame) == 0) {
                    std::vector<std::string> names;
                    for (const auto& field : output_frame.GetSchema()) names.push_back(field.name);
                    dataset::Json target, subject(rapidjson::kObjectType);
                    target.Parse(R"({"kind":"channel","locator":{"kind":"dataframe","name":""}})");
                    dataset::Set(target["locator"], "name", dataframe_name, target.GetAllocator());
                    dataset::Set(subject, "execution_id", dataset::Token(), subject.GetAllocator());
                    dataset::Set(subject, "kind", "query", subject.GetAllocator());
                    semantics::Capture capture(std::move(target), semantics::LocalDescription(querier_));
                    capture.Begin();
                    auto context =
                        capture.Context(subject, names, {{"*", "identity", "", "{}", "", true}}, stmt.SqlPart());
                    transform_writer.Key("semantic_context");
                    context.Accept(transform_writer);
                    transform_writer.Key("result_columns");
                    transform_writer.StartArray();
                    for (const auto& name : names) transform_writer.String(name.c_str());
                    transform_writer.EndArray();
                }
            }
            transform_writer.Key("contract_checks");
            transform_writer.RawValue(contract_checks.empty() ? "[]" : contract_checks.c_str(),
                                      contract_checks.empty() ? 2 : contract_checks.size(), rapidjson::kArrayType);
            transform_writer.Key("status");
            transform_writer.String(status);
            transform_writer.Key("rows");
            transform_writer.Int64(rows);
            transform_writer.Key("result_row_count");
            transform_writer.Int64(rows);
            transform_writer.Key("result_target");
            transform_writer.String(stmt.dest.c_str());
            if (managed_result) {
                transform_writer.Key("result");
                transform_writer.RawValue(managed_result_json.c_str(), managed_result_json.size(),
                                          rapidjson::kObjectType);
            }
            if (!managed_result && !managed_result_json.empty()) {
                rapidjson::Document summary;
                summary.Parse(managed_result_json.c_str());
                if (!summary.HasParseError() && summary.IsObject() &&
                    (summary.HasMember("model_output") || summary.HasMember("results_output"))) {
                    transform_writer.Key("result");
                    transform_writer.RawValue(managed_result_json.c_str(), managed_result_json.size(),
                                              rapidjson::kObjectType);
                }
            }
            if (!named_result && !managed_result) {
                transform_writer.Key("data");
                transform_writer.RawValue(result_json.c_str(), result_json.size(), rapidjson::kArrayType);
            }
            transform_writer.EndObject();
            rsp = transform_buf.GetString();
            return error::OK;
        }

        // A database relation without the optional capability keeps the regular query path.
        if (source_resolved.has_block_source || (database_block_candidate && input_database_relation.empty())) {
            if (parsed_ops.size() != 1) {
                rsp = BuildErrorJson("block stream terminal operator path currently supports one operator");
                return error::BAD_REQUEST;
            }

            IBlockStreamOperator* block_op = FindBlockOperator(parsed_ops[0].category, parsed_ops[0].name);
            if (!block_op) {
                rsp = BuildErrorJson("block stream operator not found: " + parsed_ops[0].category + "." +
                                     parsed_ops[0].name);
                return error::NOT_FOUND;
            }
            try {
                const auto& params = stmt.operator_with_params[0];
                for (const auto& kv : params) {
                    if (block_op->Configure(kv.first.c_str(), kv.second.c_str()) != 0) {
                        rsp = BuildErrorJson("block stream operator configuration failed");
                        return error::BAD_REQUEST;
                    }
                }
                if (block_op->Init("{}") != 0) {
                    rsp = BuildErrorJson("block stream operator initialization failed");
                    return error::INTERNAL_ERROR;
                }
                int64_t rows = 0;
                std::string block_error;
                BlockExecutionTerminal block_terminal = BlockExecutionTerminal::kFailed;
                const int block_rc = ExecuteBlockOperator(source_resolved.block_channels.front().get(), block_op,
                                                          block_source_residual, &block_terminal, &rows, &block_error);
                if (block_terminal == BlockExecutionTerminal::kFailed ||
                    (block_terminal != BlockExecutionTerminal::kCancelled && block_rc != 0)) {
                    rsp = BuildExecutionErrorJson(block_error.empty() ? "block stream execution failed" : block_error,
                                                  ErrorCodeId::kOpExecFail, ErrorStageId::kExecute);
                    return error::INTERNAL_ERROR;
                }
                const char* block_status = "completed";
                if (block_terminal == BlockExecutionTerminal::kStopped) {
                    block_status = "stopped";
                } else if (block_terminal == BlockExecutionTerminal::kCancelled) {
                    block_status = "cancelled";
                }
                rapidjson::StringBuffer block_buf;
                rapidjson::Writer<rapidjson::StringBuffer> block_writer(block_buf);
                block_writer.StartObject();
                block_writer.Key("status");
                block_writer.String(block_status);
                block_writer.Key("rows");
                block_writer.Int64(rows);
                block_writer.Key("result_row_count");
                block_writer.Int64(rows);
                block_writer.EndObject();
                rsp = block_buf.GetString();
                return error::OK;
            } catch (const std::exception& e) {
                rsp = BuildExecutionErrorJson(e.what(), ErrorCodeId::kOpExecFail, ErrorStageId::kExecute);
                return error::INTERNAL_ERROR;
            } catch (...) {
                rsp = BuildExecutionErrorJson("block stream execution exception", ErrorCodeId::kOpExecFail,
                                              ErrorStageId::kExecute);
                return error::INTERNAL_ERROR;
            }
        }
    }
    if (!parsed_ops.empty()) {
        auto* catalog = querier_ ? static_cast<IOperatorCatalog*>(querier_->First(IID_OPERATOR_CATALOG)) : nullptr;
        if (!catalog) {
            rsp = BuildErrorJson("operator catalog unavailable");
            return error::UNAVAILABLE;
        }
        for (const auto& op_ref : parsed_ops) {
            OperatorStatus status = catalog->QueryStatus(op_ref.category, op_ref.name);
            if (status == OperatorStatus::kNotFound) {
                rsp = BuildErrorJson("operator not found: " + op_ref.category + "." + op_ref.name);
                return error::NOT_FOUND;
            }
            if (status == OperatorStatus::kDeactivated) {
                rsp = BuildErrorJson("operator is deactivated: " + op_ref.category + "." + op_ref.name);
                return error::CONFLICT;
            }
            auto holder = FindOperator(op_ref.category, op_ref.name);
            if (!holder) {
                rsp = BuildErrorJson("operator not found: " + op_ref.category + "." + op_ref.name);
                return error::NOT_FOUND;
            }
            op_chain.push_back(holder.get());
            op_holders.push_back(std::move(holder));
        }
    }

    try {
        if (!op_chain.empty()) {
            for (size_t i = 0; i < op_chain.size(); ++i) {
                const auto& params = stmt.operator_with_params[i];
                for (const auto& kv : params) {
                    if (op_chain[i]->Configure(kv.first.c_str(), kv.second.c_str())) {
                        rsp = BuildErrorJson("operator configuration failed");
                        return error::BAD_REQUEST;
                    }
                }
            }
        }

        if (stmt.aggregation && !op_chain.empty()) {
            std::string reason;
            if (!CheckAggregateOperators(querier_, input_channels.front(), stmt, op_chain, &reason)) {
                rsp = BuildExecutionErrorJson(reason, "CONTRACT_INCOMPATIBLE", "aggregate_bind");
                return error::BAD_REQUEST;
            }
        }

        std::shared_ptr<DataFrameChannel> temp_sink;
        std::shared_ptr<IDataFrameChannel> named_df_sink;
        std::shared_ptr<IChannel> named_sink_holder;
        IChannel* sink = nullptr;

        if (!stmt.dest.empty()) {
            if (!IsQualifiedDestination(stmt.dest)) {
                rsp = BuildErrorJson("invalid INTO destination: " + stmt.dest +
                                     ", expected dataframe.<name> or <type>.<name>[.<table>]");
                return error::BAD_REQUEST;
            }
            if (IsDataframeRefName(stmt.dest)) {
                if (!ch_registry) {
                    rsp = BuildErrorJson("channel registry unavailable");
                    return error::INTERNAL_ERROR;
                }
                std::string df_name = DataframeNamePart(stmt.dest);
                auto ch = std::make_shared<DataFrameChannel>("dataframe", df_name);
                ch->Open();
                named_df_sink = ch;
                sink = ch.get();
            } else {
                sink = FindChannel(stmt.dest, &named_sink_holder);
                if (!sink) {
                    rsp = BuildErrorJson("destination channel not found: " + stmt.dest);
                    return error::NOT_FOUND;
                }
            }
        } else {
            temp_sink = std::make_shared<DataFrameChannel>("_temp", "sink");
            temp_sink->Open();
            sink = temp_sink.get();
        }

        dataset::Json semantic_target;
        auto projections = semantics::QueryProjections(stmt);
        if (!projections.empty() && input_channels.size() == 1) {
            dataset::Json locator(rapidjson::kObjectType);
            auto& a = locator.GetAllocator();
            if (std::string(input_channels.front()->Type()) == ChannelType::kDataFrame) {
                dataset::Set(locator, "kind", "dataframe", a);
                dataset::Set(locator, "name", input_channels.front()->Name(), a);
            } else if (std::string(input_channels.front()->Type()) == ChannelType::kDatabase) {
                locator = DatabaseLocator(stmt.sources.front());
            }
            if (locator.HasMember("kind")) {
                semantic_target.SetObject();
                dataset::Set(semantic_target, "kind", "channel", semantic_target.GetAllocator());
                semantic_target.AddMember("locator", dataset::Copy(locator, semantic_target.GetAllocator()),
                                          semantic_target.GetAllocator());
            }
        }
        semantics::Capture semantic_capture(std::move(semantic_target), semantics::LocalDescription(querier_));
        semantic_capture.Begin();
        dataset::Json semantic_subject(rapidjson::kObjectType);
        dataset::Set(semantic_subject, "kind", "query", semantic_subject.GetAllocator());
        dataset::Set(semantic_subject, "execution_id", dataset::Token(), semantic_subject.GetAllocator());

        int rc = 0;
        int64_t affected_rows = 0;
        std::string exec_error;
        std::string contract_checks;
        std::string sink_type(sink->Type());
        DataFrame captured_final;
        AggregateExecution aggregate;
        const bool pipeline = stmt.aggregation && !op_chain.empty();
        auto source_context = [&](const std::vector<std::string>& names) {
            semantic_capture.Finish(input_channels.size() == 1 &&
                                    (std::string(input_channels.front()->Type()) != ChannelType::kDataFrame ||
                                     FindChannel(stmt.sources.front()) == input_channels.front()));
            if (stmt.aggregation) {
                for (size_t i = 0; i < projections.size(); ++i) {
                    const auto& metadata = aggregate.plan.output->field(i)->metadata();
                    if (metadata && metadata->Contains("unit") && projections[i].function != "count")
                        projections[i].result_unit = *metadata->Get("unit");
                }
            }
            return semantic_capture.Context(semantic_subject, names, projections, stmt.SqlPart());
        };
        auto save_table = [&](const std::shared_ptr<arrow::RecordBatch>& batch, const dataset::Value& context,
                              bool summary) {
            TaskResultPublish publish;
            publish.execution_id = execution_id;
            publish.statement_index = statement_index;
            publish.stage_index = summary ? 0 : op_chain.size() + pipeline;
            publish.producer = summary ? "sql.aggregate" : "sql.final";
            publish.context_json = dataset::Encode(context);
            publish.analysis.basis_json = QueryBasis(stmt, aggregate, database_block_candidate, summary);
            auto table = arrow::Table::FromRecordBatches({batch});
            std::string manifest, issue;
            if (!table.ok())
                issue = table.status().ToString();
            else {
                publish.primary = *table;
                if (!Publish(publish, &manifest, &issue)) return true;
            }
            exec_error = pipeline ? "RESULT_CAPTURE_FAILED: " + publish.producer + ": " + issue : issue;
            return false;
        };
        const auto capture_stage = [&](size_t stage, IOperator* op, std::shared_ptr<arrow::Table> table,
                                       const std::string& check, std::string* issue) {
            try {
                if (!capture_result) return 0;
                if (!op) {
                    const auto batch = table->CombineChunksToBatch();
                    if (!batch.ok()) {
                        *issue = batch.status().ToString();
                        return -1;
                    }
                    captured_final.FromArrow(*batch);
                    return 0;
                }
                TaskResultPublish publish;
                publish.execution_id = execution_id;
                publish.statement_index = statement_index;
                publish.stage_index = stage + pipeline;
                publish.producer = op->Category() + "." + op->Name();
                if (auto* analysis = dynamic_cast<IOperatorAnalysisOutput*>(op)) {
                    if (analysis->CollectAnalysisOutput(&publish.analysis, issue)) {
                        *issue = "RESULT_CAPTURE_FAILED: " + *issue;
                        return -1;
                    }
                }
                publish.analysis.lifetime =
                    std::make_shared<std::pair<std::shared_ptr<void>, std::shared_ptr<IOperator>>>(
                        publish.analysis.lifetime, op_holders.at(stage));
                auto basis = task_results::Parse(publish.analysis.basis_json);
                dataset::Set(basis, "scope", "stage_output_before_filter", basis.GetAllocator());
                auto contract = task_results::Parse(check);
                dataset::Set(basis, "contract_check", dataset::Copy(contract, basis.GetAllocator()),
                             basis.GetAllocator());
                publish.analysis.basis_json = dataset::Encode(basis);
                publish.primary = std::move(table);
                std::string manifest;
                if (Publish(publish, &manifest, issue)) {
                    *issue = "RESULT_CAPTURE_FAILED: " + publish.producer + " [" + std::to_string(publish.stage_index) +
                             "]: " + *issue;
                    return -1;
                }
                return 0;
            } catch (const std::invalid_argument& error) {
                *issue = "RESULT_CAPTURE_FAILED: " + std::string(error.what());
                return -1;
            }
        };

        if (input_channels.size() > 1 && op_chain.empty()) {
            rsp = BuildErrorJson("multi-source FROM requires USING operator");
            return error::BAD_REQUEST;
        }
        if (input_channels.size() > 1) {
            for (const auto& source_name : stmt.sources) {
                if (!IsDataframeRefName(source_name)) {
                    rsp = BuildErrorJson("multi-source FROM only supports dataframe.* in Sprint 10");
                    return error::BAD_REQUEST;
                }
            }
            if (!stmt.where_clause.empty()) {
                rsp = BuildErrorJson("multi-source FROM does not support WHERE in Sprint 10");
                return error::BAD_REQUEST;
            }
        }

        auto execute_chain = [&](Span<IChannel*> inputs) {
            return ExecuteWithOperatorChain(
                inputs, sink, op_chain, sink_type, stmt, &affected_rows, &exec_error, &contract_checks,
                capture_result ? capture_stage
                               : std::function<int(size_t, IOperator*, std::shared_ptr<arrow::Table>,
                                                   const std::string&, std::string*)>{});
        };
        if (op_chain.empty() || stmt.aggregation) {
            if (input_channels.size() != 1) {
                rsp = BuildErrorJson("invalid source count");
                return error::BAD_REQUEST;
            }
            IChannel* source = input_channels[0];
            std::string source_type(source->Type());
            if (!stmt.aggregation && source_type == ChannelType::kDatabase && sink_type == ChannelType::kDatabase) {
                DatabaseDelivery delivery;
                auto status = TransferDatabase(
                    *dynamic_cast<IDatabaseChannel*>(source), *dynamic_cast<IDatabaseChannel*>(sink), stmt,
                    capture_result && !stmt.transfer_summary ? result_store_.get() : nullptr, &delivery);
                std::vector<std::string> names;
                if (delivery.schema) names = delivery.schema->field_names();
                semantic_capture.Finish(true);
                auto context = semantic_capture.Context(semantic_subject, names, projections, stmt.SqlPart());
                if (status.ok() && delivery.snapshot) {
                    TaskResultPublish publish;
                    publish.execution_id = execution_id;
                    publish.statement_index = statement_index;
                    publish.stage_index = 0;
                    publish.producer = "sql.final";
                    publish.context_json = dataset::Encode(context);
                    publish.analysis.basis_json = QueryBasis(stmt, aggregate, database_block_candidate);
                    std::string manifest, issue;
                    auto empty = arrow::Table::MakeEmpty(delivery.schema);
                    if (!empty.ok() ||
                        (publish.primary = *empty,
                         result_store_->PublishSnapshot(publish, *delivery.snapshot, &manifest, &issue))) {
                        delivery.stage = "result_capture";
                        status = arrow::Status::IOError(empty.ok() ? issue : empty.status().message());
                    }
                }
                delivery.state = status.ok() ? "completed" : status.IsCancelled() ? "cancelled" : "failed";
                if (!status.ok())
                    delivery.code = delivery.stage == "result_capture" ? "RESULT_CAPTURE_FAILED"
                                    : status.IsCancelled()             ? "CANCELLED"
                                                                       : "TRANSFER_FAILED";
                auto managed = delivery.ReportJson();
                if (auto control = SchedulerBatchRuntime::CurrentControl()) control->Publish(managed);
                dataset::Json response(rapidjson::kObjectType), report;
                report.Parse(managed.c_str());
                auto& a = response.GetAllocator();
                dataset::Set(response, "result", dataset::Copy(report, a), a);
                dataset::Set(response, "semantic_context", dataset::Copy(context, a), a);
                dataset::Value columns(rapidjson::kArrayType);
                for (auto& name : names) columns.PushBack(dataset::Value(name.c_str(), a), a);
                response.AddMember("result_columns", columns, a)
                    .AddMember("result_col_count", static_cast<unsigned>(names.size()), a)
                    .AddMember("rows", delivery.confirmed_rows, a)
                    .AddMember("result_row_count", delivery.confirmed_rows, a)
                    .AddMember("rows_affected", delivery.confirmed_rows, a);
                dataset::Set(response, "result_target", stmt.dest, a);
                dataset::Set(response, "status", delivery.state, a);
                if (!status.ok()) {
                    dataset::Set(response, "error", status.message(), a);
                    dataset::Set(response, "error_stage", delivery.stage, a);
                    dataset::Set(response, "error_code", delivery.code, a);
                }
                rsp = dataset::Encode(response);
                attach_results(&rsp);
                return status.ok() ? error::OK : error::INTERNAL_ERROR;
            }
            if (stmt.aggregation) {
                const auto control = SchedulerBatchRuntime::CurrentControl();
                const auto interrupted = [&] {
                    return control && (control->cancel_requested.load() || control->stop_requested.load());
                };
                const auto compute = [&]() -> AggregateBatch {
                    if (auto* db = dynamic_cast<IDatabaseChannel*>(source))
                        return ComputeDatabaseWindow(db, stmt, &aggregate, result_options_.task_bytes, interrupted);
                    if (source_type != ChannelType::kDataFrame)
                        return arrow::Status::Invalid("aggregate_bind: unsupported source");
                    DataFrame snapshot;
                    if (dynamic_cast<IDataFrameChannel*>(source)->Read(&snapshot) || !snapshot.ToArrow())
                        return arrow::Status::IOError("aggregate_read: DataFrame snapshot unavailable");
                    auto batch = snapshot.ToArrow();
                    if (!BindAggregation(stmt.aggregation, batch->schema(), &aggregate.plan, &exec_error))
                        return arrow::Status::Invalid(exec_error);
                    return ComputeAggregation(
                        aggregate.plan, [&]() -> AggregateBatch { return std::exchange(batch, nullptr); },
                        result_options_.task_bytes, interrupted);
                };
                auto output = compute();
                if (!output.ok() || interrupted()) {
                    exec_error = output.ok() ? "aggregate_cancel: interrupted" : output.status().message();
                    rc = -1;
                } else {
                    DataFrame result;
                    result.FromArrow(*output);
                    if (op_chain.empty()) {
                        rc = dynamic_cast<IDataFrameChannel*>(sink)->Write(&result);
                        if (rc)
                            exec_error = "aggregate_write: cannot write output";
                        else
                            affected_rows = result.RowCount();
                    } else if (capture_result &&
                               !save_table(*output, source_context(aggregate.plan.output->field_names()), true)) {
                        rc = -1;
                    } else {
                        DataFrameChannel summary("_aggregate", std::to_string(++tmp_channel_seq_));
                        if (summary.Open() || summary.Write(&result)) {
                            rc = -1;
                            exec_error = "aggregate_write: cannot prepare operator input";
                        } else {
                            IChannel* input = &summary;
                            rc = execute_chain(Span<IChannel*>(input));
                        }
                    }
                }
            } else if (capture_result && sink_type == ChannelType::kDatabase &&
                       source_type == ChannelType::kDataFrame) {
                DataFrameChannel buffer("_result", "transfer");
                buffer.Open();
                rc = ExecuteTransfer(source, &buffer, source_type, ChannelType::kDataFrame, stmt, block_source_residual,
                                     &affected_rows, &exec_error);
                if (!rc) rc = buffer.Read(&captured_final);
                if (!rc) {
                    std::string category, name, table;
                    if (!ParseDatabaseDestination(stmt.dest, &category, &name, &table)) return error::BAD_REQUEST;
                    affected_rows = ChannelAdapter::WriteFromDataFrame(&buffer, dynamic_cast<IDatabaseChannel*>(sink),
                                                                       table.c_str(), &exec_error);
                    if (affected_rows < 0) rc = -1;
                }
            } else {
                rc = ExecuteTransfer(source, sink, source_type, sink_type, stmt, block_source_residual, &affected_rows,
                                     &exec_error);
            }
        } else {
            rc = execute_chain(Span<IChannel*>(input_channels));
        }

        if (rc != 0) {
            std::string err = exec_error;
            if (err.empty() && !op_chain.empty()) err = op_chain.back()->LastError();
            if (err.empty()) err = "execution failed";
            if (err.rfind("source-stage filter ", 0) == 0) {
                rsp = BuildExecutionErrorJson(err, "SOURCE_FILTER_FAILED", "source_filter");
                attach_results(&rsp);
                return error::INTERNAL_ERROR;
            }
            if (err.rfind("RESULT_CAPTURE_FAILED:", 0) == 0) {
                dataset::Json failure(rapidjson::kObjectType);
                dataset::Set(failure, "error", err, failure.GetAllocator());
                dataset::Set(failure, "error_code", "RESULT_CAPTURE_FAILED", failure.GetAllocator());
                dataset::Set(failure, "error_stage", "result_capture", failure.GetAllocator());
                rsp = dataset::Encode(failure);
                attach_results(&rsp);
                return error::INTERNAL_ERROR;
            }
            const int contract_rc = ContractExecutionError(err, contract_checks, &rsp);
            if (contract_rc) {
                attach_results(&rsp);
                return contract_rc;
            }
            std::string stage = ExtractStageFromExecutionError(err);
            if (stmt.aggregation && err.rfind("aggregate_", 0) == 0) stage = err.substr(0, err.find(':'));
            if (stage.empty()) stage = "execute";
            rsp = BuildExecutionErrorJson(err, ErrorCodeId::kOpExecFail, stage);
            attach_results(&rsp);
            return error::INTERNAL_ERROR;
        }

        const auto register_output = [&]() -> int32_t {
            const auto name = DataframeNamePart(stmt.dest);
            auto previous = ch_registry->Get(name.c_str());
            if (previous && ch_registry->Unregister(name.c_str())) {
                rsp = BuildErrorJson("failed to replace dataframe channel: " + name);
                return error::INTERNAL_ERROR;
            }
            int32_t status = error::INTERNAL_ERROR;
            if (ch_registry->Register(name.c_str(), named_df_sink)) {
                rsp = BuildErrorJson("failed to register dataframe channel: " + name);
            } else {
                DataSemanticsError issue;
                if (!contracts::BindNamedOutput(querier_, name, &contract_checks, &issue)) return error::OK;
                status = ContractExecutionError(issue.code + ": " + issue.message, contract_checks, &rsp);
                if (pipeline) ch_registry->Unregister(name.c_str());
            }
            if (pipeline && previous && ch_registry->Register(name.c_str(), previous)) {
                rsp = BuildErrorJson("failed to restore dataframe channel: " + name);
                return error::INTERNAL_ERROR;
            }
            return status;
        };
        if (named_df_sink && !pipeline) {
            const auto status = register_output();
            if (status != error::OK) return status;
        }

        auto* df_sink = dynamic_cast<IDataFrameChannel*>(sink);
        DataFrame result;
        std::string result_json = "[]";
        int64_t row_count = 0;
        const bool named_dataframe_result = !stmt.dest.empty() && IsDataframeRefName(stmt.dest);
        if (df_sink && df_sink->Read(&result) == 0) {
            row_count = result.RowCount();
            if (!capture_result && !named_dataframe_result) result_json = result.ToJson();
        } else if (sink_type == ChannelType::kDatabase) {
            row_count = affected_rows;
            if (captured_final.ToArrow()) result.FromArrow(captured_final.ToArrow());
        }

        std::vector<std::string> result_names;
        for (const auto& field : result.GetSchema()) result_names.push_back(field.name);
        // A chained result has the last operator's structure, not the source aggregate projection.
        auto semantic_context =
            pipeline ? semantics::ResultContext(semantic_subject, dataset::Value(), result_names, {}, stmt.SqlPart())
                     : source_context(result_names);
        if (stmt.HasOperator() && named_dataframe_result && !pipeline) {
            dataset::Json target;
            target.Parse(R"({"kind":"channel","locator":{"kind":"dataframe","name":""}})");
            dataset::Set(target["locator"], "name", DataframeNamePart(stmt.dest), target.GetAllocator());
            semantics::Capture output_capture(std::move(target), semantics::LocalDescription(querier_));
            output_capture.Begin();
            semantic_context = output_capture.Context(semantic_subject, result_names,
                                                      {{"*", "identity", "", "{}", "", true}}, stmt.SqlPart());
        }
        if (capture_result && result.ToArrow() && !save_table(result.ToArrow(), semantic_context, false)) {
            dataset::Json failure(rapidjson::kObjectType);
            dataset::Set(failure, "error", exec_error, failure.GetAllocator());
            dataset::Set(failure, "error_code", "RESULT_CAPTURE_FAILED", failure.GetAllocator());
            dataset::Set(failure, "error_stage", "result_capture", failure.GetAllocator());
            dataset::Set(failure, "result_target", stmt.dest, failure.GetAllocator());
            failure.AddMember("rows_affected", pipeline ? 0 : affected_rows, failure.GetAllocator());
            rsp = dataset::Encode(failure);
            attach_results(&rsp);
            return error::INTERNAL_ERROR;
        }
        if (pipeline) {
            auto control = SchedulerBatchRuntime::CurrentControl();
            if (control && (control->cancel_requested.load() || control->stop_requested.load())) {
                rsp = BuildExecutionErrorJson("aggregate_cancel: interrupted before publication",
                                              ErrorCodeId::kOpExecFail, "aggregate_cancel");
                attach_results(&rsp);
                return error::INTERNAL_ERROR;
            }
            if (named_df_sink) {
                const auto status = register_output();
                if (status != error::OK) {
                    attach_results(&rsp);
                    return status;
                }
            }
        }
        dataset::Json result_table;
        if (!named_dataframe_result) result_table.Parse(result_json.c_str());
        rapidjson::StringBuffer buf;
        rapidjson::Writer<rapidjson::StringBuffer> w(buf);
        w.StartObject();
        w.Key("semantic_context");
        semantic_context.Accept(w);
        w.Key("result_columns");
        w.StartArray();
        for (const auto& name : result_names) w.String(name.c_str());
        w.EndArray();
        if (!capture_result && result_table.IsObject()) {
            w.Key("result_values");
            result_table["data"].Accept(w);
        }
        w.Key("result_col_count");
        w.Uint(static_cast<unsigned>(result_names.size()));
        w.Key("status");
        w.String("completed");
        w.Key("rows");
        w.Int64(row_count);
        w.Key("result_row_count");
        w.Int64(row_count);
        w.Key("result_target");
        w.String(stmt.dest.c_str());
        if (!contract_checks.empty()) {
            w.Key("contract_checks");
            w.RawValue(contract_checks.c_str(), contract_checks.size(), rapidjson::kArrayType);
        }
        if (!capture_result && !named_dataframe_result) {
            w.Key("data");
            w.RawValue(result_json.c_str(), result_json.size(), rapidjson::kArrayType);
        }
        w.EndObject();
        rsp = buf.GetString();
        attach_results(&rsp);
        return error::OK;

    } catch (const std::exception& e) {
        std::string err = std::string("internal error: ") + e.what();
        LOG_ERROR("SchedulerPlugin::HandleExecute: exception: %s", err.c_str());
        rsp = BuildErrorJson(err);
        return error::INTERNAL_ERROR;
    } catch (...) {
        LOG_ERROR("SchedulerPlugin::HandleExecute: unknown exception");
        rsp = BuildErrorJson("internal error: unknown exception");
        return error::INTERNAL_ERROR;
    }
}

// --- HandleGetChannels ---
int32_t SchedulerPlugin::HandleGetChannels(const std::string&, const std::string&, std::string& rsp) {
    auto* ch_registry = querier_ ? static_cast<IChannelRegistry*>(querier_->First(IID_CHANNEL_REGISTRY)) : nullptr;
    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartArray();

    // 内部通道表
    auto managed_snapshot = SnapshotManagedChannels();
    for (auto& [key, ch_ptr] : managed_snapshot) {
        auto* ch = ch_ptr.get();
        w.StartObject();
        w.Key("category");
        w.String(ch->Category());
        w.Key("name");
        w.String(ch->Name());
        w.Key("type");
        w.String(ch->Type());
        w.Key("schema");
        w.String(ch->Schema());
        w.EndObject();
    }

    // 具名 DataFrame 通道（CatalogPlugin 注册中心）
    if (ch_registry) {
        ch_registry->List([&w](const char* name, std::shared_ptr<IChannel> ch) {
            if (!name || !ch) return;
            w.StartObject();
            w.Key("category");
            w.String(ch->Category());
            w.Key("name");
            w.String(name);
            w.Key("type");
            w.String(ch->Type());
            w.Key("schema");
            w.String(ch->Schema());
            w.EndObject();
        });
    }

    // 静态注册的通道（通过 IQuerier）
    if (querier_) {
        querier_->Traverse(IID_CHANNEL, [&w](void* p) -> int {
            auto* ch = static_cast<IChannel*>(p);
            w.StartObject();
            w.Key("category");
            w.String(ch->Category());
            w.Key("name");
            w.String(ch->Name());
            w.Key("type");
            w.String(ch->Type());
            w.Key("schema");
            w.String(ch->Schema());
            w.EndObject();
            return 0;
        });

        // 数据库通道（通过 IDatabaseFactory）
        auto* factory = static_cast<IDatabaseFactory*>(querier_->First(IID_DATABASE_FACTORY));
        if (factory) {
            factory->List([&w](const char* type, const char* name, const char* config_json) {
                w.StartObject();
                w.Key("category");
                w.String(type);
                w.Key("name");
                w.String(name);
                w.Key("type");
                w.String(ChannelType::kDatabase);
                // 从 config_json 提取 database 字段作为 schema 展示
                std::string db_label;
                if (config_json) {
                    rapidjson::Document cfg;
                    cfg.Parse(config_json);
                    if (!cfg.HasParseError() && cfg.IsObject()) {
                        if (cfg.HasMember("database") && cfg["database"].IsString()) {
                            db_label = cfg["database"].GetString();
                        } else if (cfg.HasMember("path") && cfg["path"].IsString()) {
                            db_label = cfg["path"].GetString();
                        }
                    }
                }
                w.Key("schema");
                w.String(db_label.c_str());
                w.EndObject();
            });
        }

        // 流式通道（通过 IStreamFactory）
        auto* stream_factory = static_cast<IStreamFactory*>(querier_->First(IID_STREAM_FACTORY));
        if (stream_factory) {
            stream_factory->List([&w](const char* type, const char* name, IStreamChannel* stream_ch) {
                if (!stream_ch || !type || !name) return;
                w.StartObject();
                w.Key("category");
                w.String(type);
                w.Key("name");
                w.String(name);
                w.Key("type");
                w.String(stream_ch->Type());
                w.Key("schema");
                w.String(stream_ch->Schema());
                w.EndObject();
            });
        }

        TraverseBlockFactories([&w](IBlockStreamFactory* factory) -> int {
            factory->List([&w](const char* type, const char* name, IBlockStreamChannel* channel) {
                if (!type || !name || !channel) return;
                w.StartObject();
                w.Key("category");
                w.String(channel->Category());
                w.Key("name");
                w.String(channel->Name());
                w.Key("type");
                w.String(channel->Type());
                w.Key("schema");
                w.String(channel->Schema());
                w.EndObject();
            });
            return 0;
        });
    }

    w.EndArray();
    rsp = buf.GetString();
    return error::OK;
}

// --- HandleQueryStreamChannelDefinitions ---
int32_t SchedulerPlugin::HandleQueryStreamChannelDefinitions(const std::string&, const std::string&, std::string& rsp) {
    auto* builtin_registry = querier_ ? static_cast<IBuiltinRegistry*>(querier_->First(IID_BUILTIN_REGISTRY)) : nullptr;
    if (!builtin_registry) {
        rsp = BuildErrorJson("builtin registry unavailable");
        return error::UNAVAILABLE;
    }

    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("definitions");
    w.StartArray();

    const auto write_definition = [&w](const StreamChannelTypeDescriptor& def,
                                       const BlockStreamChannelTypeDescriptor* block = nullptr) {
        w.StartObject();
        w.Key("channel_type");
        w.String(def.type.c_str());
        w.Key("display_name");
        w.String(def.display_name.c_str());

        w.Key("allowed_roles");
        w.StartArray();
        for (const auto& role : def.allowed_roles) {
            w.String(role.c_str());
        }
        w.EndArray();

        w.Key("option_schema");
        w.StartArray();
        for (const auto& field : def.option_schema) {
            w.StartObject();
            w.Key("key");
            w.String(field.key.c_str());
            w.Key("type");
            w.String(field.type.c_str());
            w.Key("required");
            w.Bool(field.required);
            w.Key("default_value");
            w.String(field.default_value.c_str());
            w.Key("enum_values");
            w.StartArray();
            for (const auto& value : field.enum_values) {
                w.String(value.c_str());
            }
            w.EndArray();
            w.Key("min_value");
            w.Int64(field.min_value);
            w.Key("max_value");
            w.Int64(field.max_value);
            w.Key("has_range");
            w.Bool(field.has_range);
            w.Key("power_of_two");
            w.Bool(field.power_of_two);
            w.Key("desc");
            w.String(field.desc.c_str());
            w.EndObject();
        }
        w.EndArray();
        if (block) {
            w.Key("is_finite");
            w.Bool(block->is_finite);
            w.Key("supports_reset");
            w.Bool(block->supports_reset);
        }
        w.EndObject();
    };
    builtin_registry->ListStreamChannelTypes([&](const auto& def) { write_definition(def); });
    querier_->Traverse(IID_BLOCK_STREAM_CHANNEL_DESCRIPTOR, [&](void* value) {
        static_cast<IBlockStreamChannelDescriptor*>(value)->DescribeChannelTypes([&](const auto& block) {
            StreamChannelTypeDescriptor def;
            def.type = block.channel_type;
            def.display_name = block.display_name;
            def.allowed_roles = block.allowed_roles;
            def.option_schema = block.option_schema;
            write_definition(def, &block);
        });
        return 0;
    });

    w.EndArray();
    w.EndObject();
    rsp = buf.GetString();
    return error::OK;
}

// --- HandleQueryStreamChannels ---
int32_t SchedulerPlugin::HandleQueryStreamChannels(const std::string&, const std::string&, std::string& rsp) {
    SweepFinishedTaskLeases();
    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("channels");
    w.StartArray();

    auto* stream_manager = querier_ ? static_cast<IStreamManager*>(querier_->First(IID_STREAM_MANAGER)) : nullptr;
    auto* stream_factory = querier_ ? static_cast<IStreamFactory*>(querier_->First(IID_STREAM_FACTORY)) : nullptr;
    if (stream_manager) {
        stream_manager->QueryChannels([this, stream_factory, &w](const std::string& type, const std::string& name,
                                                                 const std::string& option, const std::string& status) {
            const std::string key = MakeStreamChannelKey(type, name);
            uint32_t in_use_count = 0;
            {
                std::lock_guard<std::mutex> lock(stream_channel_refs_mu_);
                auto it = stream_channel_ref_counts_.find(key);
                if (it != stream_channel_ref_counts_.end()) in_use_count = it->second;
            }
            IStreamChannel* stream_ch = stream_factory ? stream_factory->Get(type.c_str(), name.c_str()) : nullptr;
            const std::string role = ReadRoleFromOption(option);

            rapidjson::Document option_doc;
            std::string option_parse_err;
            const bool option_ok =
                (ParseOptionObject(option, &option_doc, &option_parse_err) == 0 && option_doc.IsObject());

            w.StartObject();
            w.Key("type");
            w.String(type.c_str());
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String(role.c_str());
            w.Key("option");
            w.String(option.c_str());
            w.Key("option_json");
            if (option_ok) {
                rapidjson::Document option_only;
                option_only.SetObject();
                auto& alloc = option_only.GetAllocator();
                for (auto it = option_doc.MemberBegin(); it != option_doc.MemberEnd(); ++it) {
                    if (std::string(it->name.GetString()) == "role") continue;
                    rapidjson::Value key_json;
                    key_json.SetString(it->name.GetString(), alloc);
                    rapidjson::Value val_json;
                    val_json.CopyFrom(it->value, alloc);
                    option_only.AddMember(key_json, val_json, alloc);
                }
                const std::string option_json = OptionObjectToJson(option_only);
                w.RawValue(option_json.c_str(), option_json.size(), rapidjson::kObjectType);
            } else {
                w.StartObject();
                w.EndObject();
            }
            w.Key("status");
            w.String(status.c_str());
            w.Key("in_use");
            w.Bool(in_use_count > 0);
            w.Key("capacity");
            w.Uint64(stream_ch ? stream_ch->Capacity() : 0);
            w.Key("size");
            w.Uint64(stream_ch ? stream_ch->Size() : 0);
            w.Key("is_finite");
            w.Bool(stream_ch ? stream_ch->IsFinite() : false);
            w.Key("is_finished");
            w.Bool(stream_ch ? stream_ch->IsFinished() : true);
            w.Key("derived_channels");
            w.StartArray();
            if (stream_ch && stream_ch->IsHubChannel() &&
                IEquals(stream_ch->HubModeHint() ? stream_ch->HubModeHint() : "", "split")) {
                for (size_t i = 0; i < stream_ch->HubPartitionCount(); ++i) {
                    auto partition = stream_ch->HubPartition(i);
                    if (!partition) continue;
                    std::string part_status = "running";
                    if (partition->IsFinished() && partition->IsEmpty()) {
                        part_status = "stopped";
                    } else if (partition->IsFinished()) {
                        part_status = "draining";
                    }
                    w.StartObject();
                    w.Key("index");
                    w.Uint(static_cast<unsigned>(i));
                    w.Key("name");
                    w.String(partition->Name());
                    w.Key("status");
                    w.String(part_status.c_str());
                    w.Key("capacity");
                    w.Uint64(partition->Capacity());
                    w.Key("size");
                    w.Uint64(partition->Size());
                    w.Key("is_finite");
                    w.Bool(partition->IsFinite());
                    w.Key("is_finished");
                    w.Bool(partition->IsFinished());
                    w.EndObject();
                }
            }
            w.EndArray();
            w.EndObject();
        });
    }

    std::map<std::string, BlockStreamChannelTypeDescriptor> block_types;
    if (querier_)
        querier_->Traverse(IID_BLOCK_STREAM_CHANNEL_DESCRIPTOR, [&](void* value) {
            static_cast<IBlockStreamChannelDescriptor*>(value)->DescribeChannelTypes(
                [&](const auto& def) { block_types.emplace(def.channel_type, def); });
            return 0;
        });
    TraverseBlockManagers([&w, &block_types](IBlockStreamManager* manager) -> int {
        manager->QueryChannels([&w, &block_types](const std::string& type, const std::string& name,
                                                  const std::string& option, const std::string& status) {
            w.StartObject();
            w.Key("type");
            w.String(type.c_str());
            w.Key("name");
            w.String(name.c_str());
            w.Key("role");
            w.String("source");
            w.Key("option");
            w.String(option.c_str());
            w.Key("option_json");
            rapidjson::Document option_doc;
            option_doc.Parse(option.c_str());
            if (!option_doc.HasParseError() && option_doc.IsObject()) {
                w.RawValue(option.c_str(), option.size(), rapidjson::kObjectType);
            } else {
                w.StartObject();
                w.EndObject();
            }
            w.Key("status");
            w.String(status.c_str());
            const auto definition = block_types.find(type);
            const bool finite = definition == block_types.end() || definition->second.is_finite;
            w.Key("in_use");
            w.Bool(status == "busy");
            w.Key("is_finite");
            w.Bool(finite);
            w.Key("is_finished");
            w.Bool(finite && status != "running");
            w.Key("supports_reset");
            w.Bool(definition != block_types.end() && definition->second.supports_reset);
            w.EndObject();
        });
        return 0;
    });

    w.EndArray();
    w.EndObject();
    rsp = buf.GetString();
    return error::OK;
}

int32_t SchedulerPlugin::HandleAddStreamChannel(const std::string&, const std::string& req, std::string& rsp) {
    auto* stream_manager = querier_ ? static_cast<IStreamManager*>(querier_->First(IID_STREAM_MANAGER)) : nullptr;

    rapidjson::Document doc;
    doc.Parse(req.c_str());
    if (doc.HasParseError() || !doc.IsObject()) {
        rsp = BuildErrorJson("invalid request body");
        return error::BAD_REQUEST;
    }

    if (!ValidateStreamDefinition(doc)) {
        rsp = BuildErrorJson("invalid stream definition, expected top-level type/name/role/options object");
        return error::BAD_REQUEST;
    }
    const std::string type = doc["type"].GetString();
    const std::string name = doc["name"].GetString();
    const std::string role_raw = doc.HasMember("role") ? doc["role"].GetString() : "";
    const rapidjson::Value* options_obj = doc.HasMember("options") ? &doc["options"] : nullptr;
    std::string role = role_raw.empty() ? "both" : NormalizeStreamRole(role_raw);
    if (role.empty()) {
        rsp = BuildErrorJson("invalid role, expected source|sink|both");
        return error::BAD_REQUEST;
    }

    if (role == "source") {
        std::string option;
        if (options_obj) {
            option = OptionObjectToJson(*options_obj);
        } else {
            option = "{}";
        }
        const auto route = RouteBlockManagers(
            [&](IBlockStreamManager* manager) { return manager->AddChannel(ToLowerAscii(type), name, option); }, false);
        if (route.conflict) {
            rsp = BuildErrorJson("multiple block stream managers accepted request: " + type + "." + name);
            return error::CONFLICT;
        }
        if (route.accepted_count == 1) {
            if (route.accepted_rc != 0) {
                rsp = BuildErrorJson((route.accepted_rc == ENODEV ? "channel backend unavailable: "
                                                                  : "add block stream channel failed: ") +
                                     type + "." + name);
                return route.accepted_rc == ENODEV ? error::UNAVAILABLE
                                                   : MapStreamManagerErrorToStatus(route.accepted_rc);
            }
            rsp = R"({"ok":true})";
            return error::OK;
        }
    }
    if (!stream_manager) {
        rsp = BuildErrorJson("stream manager unavailable");
        return error::UNAVAILABLE;
    }

    auto* builtin_registry = querier_ ? static_cast<IBuiltinRegistry*>(querier_->First(IID_BUILTIN_REGISTRY)) : nullptr;
    if (builtin_registry) {
        StreamChannelTypeDescriptor def;
        if (builtin_registry->FindStreamChannelType(type, &def) != 0) {
            rsp = BuildErrorJson("unsupported stream channel type: " + type);
            return error::BAD_REQUEST;
        }
        bool allowed = def.allowed_roles.empty();
        for (const auto& item : def.allowed_roles) {
            if (NormalizeStreamRole(item) == role) {
                allowed = true;
                break;
            }
        }
        if (!allowed) {
            rsp = BuildErrorJson("role is not allowed for stream type: " + type);
            return error::BAD_REQUEST;
        }
    }

    std::string option;
    if (options_obj) {
        option = BuildOptionWithRoleJson(options_obj, role);
    } else {
        option = BuildOptionWithRoleJson(nullptr, role);
    }

    const int rc = stream_manager->AddChannel(ToLowerAscii(type), name, option);
    if (rc != 0) {
        rsp = BuildErrorJson("add stream channel failed: " + type + "." + name);
        return MapStreamManagerErrorToStatus(rc);
    }
    {
        std::lock_guard<std::mutex> lock(stream_channel_refs_mu_);
        stream_channel_versions_[MakeStreamChannelKey(type, name)] += 1;
    }
    rsp = R"({"ok":true})";
    return error::OK;
}

int32_t SchedulerPlugin::HandleModifyStreamChannel(const std::string&, const std::string& req, std::string& rsp) {
    auto* stream_manager = querier_ ? static_cast<IStreamManager*>(querier_->First(IID_STREAM_MANAGER)) : nullptr;

    rapidjson::Document doc;
    doc.Parse(req.c_str());
    if (doc.HasParseError() || !doc.IsObject()) {
        rsp = BuildErrorJson("invalid request body");
        return error::BAD_REQUEST;
    }

    if (!ValidateStreamDefinition(doc)) {
        rsp = BuildErrorJson("invalid stream definition, expected top-level type/name/role/options object");
        return error::BAD_REQUEST;
    }
    const std::string type = doc["type"].GetString();
    const std::string name = doc["name"].GetString();
    const std::string role_raw = doc.HasMember("role") ? doc["role"].GetString() : "";
    const rapidjson::Value* options_obj = doc.HasMember("options") ? &doc["options"] : nullptr;
    std::string role = role_raw.empty() ? "both" : NormalizeStreamRole(role_raw);
    if (role.empty()) {
        rsp = BuildErrorJson("invalid role, expected source|sink|both");
        return error::BAD_REQUEST;
    }

    {
        std::string option;
        if (options_obj) {
            option = OptionObjectToJson(*options_obj);
        } else {
            option = "{}";
        }
        const auto owners = FindBlockManagerOwners(type, name);
        if (owners.size() > 1) {
            rsp = BuildErrorJson("multiple block stream managers own channel: " + type + "." + name);
            return error::CONFLICT;
        }
        if (!owners.empty() && role != "source") {
            rsp = BuildErrorJson("block stream channel role must be source: " + type + "." + name);
            return error::BAD_REQUEST;
        }
        std::unique_ptr<void, std::function<void(void*)>> mutation_guard;
        if (!owners.empty()) {
            SweepFinishedTaskLeases();
            const std::string key = MakeStreamChannelKey(type, name);
            std::string mutation_reason;
            const int mutation_rc = TryBeginStreamChannelMutation(key, &mutation_reason);
            if (mutation_rc != 0) {
                rsp = BuildExecutionErrorJson("block stream channel is in use: " + type + "." + name,
                                              ErrorCodeId::kStreamChannelInUse, ErrorStageId::kModify);
                return error::CONFLICT;
            }
            mutation_guard = std::unique_ptr<void, std::function<void(void*)>>(
                reinterpret_cast<void*>(1), [this, key](void*) { EndStreamChannelMutation(key); });
        }
        if (!owners.empty()) {
            const int rc = owners.front()->ModifyChannel(ToLowerAscii(type), name, option);
            if (rc != 0) {
                rsp = BuildErrorJson(
                    (rc == ENODEV ? "channel backend unavailable: " : "modify block stream channel failed: ") + type +
                    "." + name);
                return rc == ENODEV ? error::UNAVAILABLE : MapStreamManagerErrorToStatus(rc);
            }
            rsp = R"({"ok":true})";
            return error::OK;
        }
        if (role == "source") {
            const auto route = RouteBlockManagers(
                [&](IBlockStreamManager* manager) { return manager->ModifyChannel(ToLowerAscii(type), name, option); },
                true);
            if (route.conflict) {
                rsp = BuildErrorJson("multiple block stream managers accepted request: " + type + "." + name);
                return error::CONFLICT;
            }
            if (route.accepted_count == 1) {
                if (route.accepted_rc != 0) {
                    rsp = BuildErrorJson("modify block stream channel failed: " + type + "." + name);
                    return route.accepted_rc == ENODEV ? error::UNAVAILABLE
                                                       : MapStreamManagerErrorToStatus(route.accepted_rc);
                }
                rsp = R"({"ok":true})";
                return error::OK;
            }
            if (route.not_found_count != 0 && !stream_manager) {
                rsp = BuildErrorJson("block stream channel not found: " + type + "." + name);
                return error::NOT_FOUND;
            }
        }
    }
    if (!stream_manager) {
        rsp = BuildErrorJson("stream manager unavailable");
        return error::UNAVAILABLE;
    }
    auto* builtin_registry = querier_ ? static_cast<IBuiltinRegistry*>(querier_->First(IID_BUILTIN_REGISTRY)) : nullptr;
    if (builtin_registry) {
        StreamChannelTypeDescriptor def;
        if (builtin_registry->FindStreamChannelType(type, &def) != 0) {
            rsp = BuildErrorJson("unsupported stream channel type: " + type);
            return error::BAD_REQUEST;
        }
        bool allowed = def.allowed_roles.empty();
        for (const auto& item : def.allowed_roles) {
            if (NormalizeStreamRole(item) == role) {
                allowed = true;
                break;
            }
        }
        if (!allowed) {
            rsp = BuildErrorJson("role is not allowed for stream type: " + type);
            return error::BAD_REQUEST;
        }
    }
    std::string option;
    if (options_obj) {
        option = BuildOptionWithRoleJson(options_obj, role);
    } else {
        option = BuildOptionWithRoleJson(nullptr, role);
    }

    SweepFinishedTaskLeases();
    const std::string key = MakeStreamChannelKey(type, name);
    std::string mutation_reason;
    const int mutation_rc = TryBeginStreamChannelMutation(key, &mutation_reason);
    if (mutation_rc != 0) {
        if (mutation_reason == "source_in_use") {
            rsp = BuildExecutionErrorJson("stream source is in use", ErrorCodeId::kStreamSourceInUse,
                                          ErrorStageId::kModify);
            return error::CONFLICT;
        }
        if (mutation_reason == "mutating") {
            rsp = BuildExecutionErrorJson("stream channel is mutating", ErrorCodeId::kStreamChannelMutating,
                                          ErrorStageId::kModify);
            return error::CONFLICT;
        }
        rsp = BuildExecutionErrorJson("stream channel is in use", ErrorCodeId::kStreamChannelInUse,
                                      ErrorStageId::kModify);
        return error::CONFLICT;
    }
    auto mutation_guard = std::unique_ptr<void, std::function<void(void*)>>(
        reinterpret_cast<void*>(1), [this, key](void*) { EndStreamChannelMutation(key); });

    const int rc = stream_manager->ModifyChannel(ToLowerAscii(type), name, option);
    if (rc != 0) {
        rsp = BuildErrorJson("modify stream channel failed: " + type + "." + name);
        return MapStreamManagerErrorToStatus(rc);
    }
    mutation_guard.reset();
    rsp = R"({"ok":true})";
    return error::OK;
}

int32_t SchedulerPlugin::HandleResetStreamChannel(const std::string&, const std::string& req, std::string& rsp) {
    auto* stream_manager = querier_ ? static_cast<IStreamManager*>(querier_->First(IID_STREAM_MANAGER)) : nullptr;
    if (!stream_manager) {
        rsp = BuildErrorJson("stream manager unavailable");
        return error::UNAVAILABLE;
    }

    rapidjson::Document doc;
    doc.Parse(req.c_str());
    if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("type") || !doc["type"].IsString() ||
        !doc.HasMember("name") || !doc["name"].IsString()) {
        rsp = BuildErrorJson("invalid request, expected {\"type\":\"...\",\"name\":\"...\"}");
        return error::BAD_REQUEST;
    }

    const std::string type = doc["type"].GetString();
    const std::string name = doc["name"].GetString();
    const std::string type_l = ToLowerAscii(type);

    SweepFinishedTaskLeases();
    const std::string key = MakeStreamChannelKey(type, name);
    std::string mutation_reason;
    const int mutation_rc = TryBeginStreamChannelMutation(key, &mutation_reason);
    if (mutation_rc != 0) {
        if (mutation_reason == "source_in_use") {
            rsp = BuildExecutionErrorJson("stream source is in use", ErrorCodeId::kStreamSourceInUse,
                                          ErrorStageId::kModify);
            return error::CONFLICT;
        }
        if (mutation_reason == "mutating") {
            rsp = BuildExecutionErrorJson("stream channel is mutating", ErrorCodeId::kStreamChannelMutating,
                                          ErrorStageId::kModify);
            return error::CONFLICT;
        }
        rsp = BuildExecutionErrorJson("stream channel is in use", ErrorCodeId::kStreamChannelInUse,
                                      ErrorStageId::kModify);
        return error::CONFLICT;
    }
    auto mutation_guard = std::unique_ptr<void, std::function<void(void*)>>(
        reinterpret_cast<void*>(1), [this, key](void*) { EndStreamChannelMutation(key); });

    bool found = false;
    std::string current_option;
    stream_manager->QueryChannels(
        [&](const std::string& item_type, const std::string& item_name, const std::string& option, const std::string&) {
            if (found) return;
            if (ToLowerAscii(item_type) == type_l && item_name == name) {
                found = true;
                current_option = option;
            }
        });
    if (!found) {
        rsp = BuildErrorJson("stream channel not found: " + type + "." + name);
        return error::NOT_FOUND;
    }

    const int rc = stream_manager->ModifyChannel(type_l, name, current_option);
    if (rc != 0) {
        rsp = BuildErrorJson("reset stream channel failed: " + type + "." + name);
        return MapStreamManagerErrorToStatus(rc);
    }

    mutation_guard.reset();
    rsp = R"({"ok":true})";
    return error::OK;
}

int32_t SchedulerPlugin::HandleRemoveStreamChannel(const std::string&, const std::string& req, std::string& rsp) {
    auto* stream_manager = querier_ ? static_cast<IStreamManager*>(querier_->First(IID_STREAM_MANAGER)) : nullptr;

    rapidjson::Document doc;
    doc.Parse(req.c_str());
    if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("type") || !doc["type"].IsString() ||
        !doc.HasMember("name") || !doc["name"].IsString()) {
        rsp = BuildErrorJson("invalid request, expected {\"type\":\"...\",\"name\":\"...\"}");
        return error::BAD_REQUEST;
    }
    const std::string type = doc["type"].GetString();
    const std::string name = doc["name"].GetString();

    {
        const auto owners = FindBlockManagerOwners(type, name);
        if (owners.size() > 1) {
            rsp = BuildErrorJson("multiple block stream managers own channel: " + type + "." + name);
            return error::CONFLICT;
        }
        std::unique_ptr<void, std::function<void(void*)>> mutation_guard;
        std::string mutation_key;
        if (!owners.empty()) {
            SweepFinishedTaskLeases();
            mutation_key = MakeStreamChannelKey(type, name);
            std::string mutation_reason;
            const int mutation_rc = TryBeginStreamChannelMutation(mutation_key, &mutation_reason);
            if (mutation_rc != 0) {
                rsp = BuildExecutionErrorJson("block stream channel is in use: " + type + "." + name,
                                              ErrorCodeId::kStreamChannelInUse, ErrorStageId::kRemove);
                return error::CONFLICT;
            }
            mutation_guard = std::unique_ptr<void, std::function<void(void*)>>(
                reinterpret_cast<void*>(1), [this, mutation_key](void*) { EndStreamChannelMutation(mutation_key); });
        }
        if (!owners.empty()) {
            const int rc = owners.front()->RemoveChannel(ToLowerAscii(type), name);
            if (rc != 0) {
                rsp = BuildErrorJson("remove block stream channel failed: " + type + "." + name);
                return MapStreamManagerErrorToStatus(rc);
            }
            rsp = R"({"ok":true})";
            return error::OK;
        }
        const auto route = RouteBlockManagers(
            [&](IBlockStreamManager* manager) { return manager->RemoveChannel(ToLowerAscii(type), name); }, true);
        if (route.conflict) {
            rsp = BuildErrorJson("multiple block stream managers accepted request: " + type + "." + name);
            return error::CONFLICT;
        }
        if (route.accepted_count == 1) {
            if (route.accepted_rc != 0) {
                rsp = BuildErrorJson("remove block stream channel failed: " + type + "." + name);
                return route.accepted_rc == ENODEV ? error::UNAVAILABLE
                                                   : MapStreamManagerErrorToStatus(route.accepted_rc);
            }
            rsp = R"({"ok":true})";
            return error::OK;
        }
        if (route.not_found_count != 0 && !stream_manager) {
            rsp = BuildErrorJson("block stream channel not found: " + type + "." + name);
            return error::NOT_FOUND;
        }
    }
    if (!stream_manager) {
        rsp = BuildErrorJson("stream manager unavailable");
        return error::UNAVAILABLE;
    }

    SweepFinishedTaskLeases();
    const std::string key = MakeStreamChannelKey(type, name);
    std::string mutation_reason;
    const int mutation_rc = TryBeginStreamChannelMutation(key, &mutation_reason);
    if (mutation_rc != 0) {
        if (mutation_reason == "source_in_use") {
            rsp = BuildExecutionErrorJson("stream source is in use", ErrorCodeId::kStreamSourceInUse,
                                          ErrorStageId::kRemove);
            return error::CONFLICT;
        }
        if (mutation_reason == "mutating") {
            rsp = BuildExecutionErrorJson("stream channel is mutating", ErrorCodeId::kStreamChannelMutating,
                                          ErrorStageId::kRemove);
            return error::CONFLICT;
        }
        rsp = BuildExecutionErrorJson("stream channel is in use", ErrorCodeId::kStreamChannelInUse,
                                      ErrorStageId::kRemove);
        return error::CONFLICT;
    }
    auto mutation_guard = std::unique_ptr<void, std::function<void(void*)>>(
        reinterpret_cast<void*>(1), [this, key](void*) { EndStreamChannelMutation(key); });

    const int rc = stream_manager->RemoveChannel(ToLowerAscii(type), name);
    if (rc != 0) {
        rsp = BuildErrorJson("remove stream channel failed: " + type + "." + name);
        return MapStreamManagerErrorToStatus(rc);
    }
    mutation_guard.reset();
    rsp = R"({"ok":true})";
    return error::OK;
}

// --- HandleRefreshOperators ---
int32_t SchedulerPlugin::HandleRefreshOperators(const std::string&, const std::string&, std::string& rsp) {
    if (!querier_) {
        rsp = R"({"error":"querier not initialized"})";
        return error::INTERNAL_ERROR;
    }
    auto* bridge = static_cast<IBridge*>(querier_->First(IID_BRIDGE));
    if (bridge) {
        int rc = bridge->Refresh();
        if (rc == 0) {
            rsp = R"({"status":"refreshed"})";
            return error::OK;
        } else {
            rsp = R"({"error":"refresh failed"})";
            return error::INTERNAL_ERROR;
        }
    } else {
        rsp = R"({"error":"bridge not available"})";
        return error::NOT_FOUND;
    }
}

}  // namespace scheduler
}  // namespace flowsql
