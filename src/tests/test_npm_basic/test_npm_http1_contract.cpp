// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <operators/npm_basic/modules/http1/npm_http1_contract.h>

#include <arrow/api.h>

#include <cassert>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace npm = flowsql::npm;

namespace {

static_assert(std::is_same_v<decltype(std::declval<npm::NpmHttp1DirectionState>().header_bytes), std::string>);
static_assert(std::is_same_v<decltype(std::declval<npm::NpmHttp1Transaction>().fifo_position), uint64_t>);

void TestOwnedInternalState() {
    npm::NpmHttp1DirectionState direction;
    assert(direction.origin == npm::NpmTcpStreamOrigin::kUnknown);
    assert(direction.header_bytes.empty() && direction.header_bytes_seen == 0);
    assert(direction.chunk_line_value == 0 && direction.chunk_line_bytes == 0 && direction.trailer_bytes_seen == 0);
    assert(!direction.gap_seen && !direction.ended && !direction.alignment_lost);
    std::string input = "GET / HTTP/1.1\r\n";
    direction.header_bytes = input;
    input.clear();
    assert(direction.header_bytes == "GET / HTTP/1.1\r\n");
    npm::NpmHttp1Transaction transaction;
    assert(transaction.fifo_position == 0 && transaction.informational_count == 0);
}

template <typename Builder, typename Value>
std::shared_ptr<arrow::Array> Values(std::initializer_list<std::optional<Value>> values) {
    Builder builder;
    for (const auto& value : values) assert((value ? builder.Append(*value) : builder.AppendNull()).ok());
    std::shared_ptr<arrow::Array> result;
    assert(builder.Finish(&result).ok());
    return result;
}

void TestConfigAndPlan() {
    using Error = npm::NpmHttp1ConfigError;
    npm::NpmHttp1Config config;
    config.primary_label_ids = {77};
    const auto reject = [&](std::string_view json, Error error, std::string_view path) {
        const auto status = npm::ParseNpmHttp1Config(json, &config);
        assert(status.error == error && status.path == path);
        assert(config.primary_label_ids == std::vector<uint32_t>{77});
        assert(config.response_timeout_ns == npm::kNpmHttp1DefaultResponseTimeoutNs);
    };
    reject("", Error::kMissing, "/http1");
    reject("null", Error::kInvalidType, "/http1");
    reject("{}", Error::kMissing, "/http1/primary_label_ids");
    reject(R"({"primary_label_ids":null})", Error::kInvalidType, "/http1/primary_label_ids");
    reject(R"({"primary_label_ids":[]})", Error::kInvalidRange, "/http1/primary_label_ids");
    reject(R"({"primary_label_ids":[0]})", Error::kInvalidRange, "/http1/primary_label_ids/0");
    reject(R"({"primary_label_ids":[1,1]})", Error::kInvalidRange, "/http1/primary_label_ids/1");
    reject(R"({"primary_label_ids":[4294967296]})", Error::kInvalidRange, "/http1/primary_label_ids/0");
    reject(R"({"primary_label_ids":["1"]})", Error::kInvalidType, "/http1/primary_label_ids/0");
    reject(R"({"primary_label_ids":[1],"extra":0})", Error::kUnknownField, "/http1/extra");
    reject(R"({"primary_label_ids":[1],"primary_label_ids":[2]})", Error::kDuplicateField, "/http1/primary_label_ids");
    reject(R"({"primary_label_ids":[1],"response_timeout_ns":null})", Error::kInvalidType,
           "/http1/response_timeout_ns");
    reject(R"({"primary_label_ids":[1],"response_timeout_ns":999999})", Error::kInvalidRange,
           "/http1/response_timeout_ns");
    reject(R"({"primary_label_ids":[1],"response_timeout_ns":300000000001})", Error::kInvalidRange,
           "/http1/response_timeout_ns");
    reject(R"({"primary_label_ids":[1],"max_pending_per_session":0})", Error::kInvalidRange,
           "/http1/max_pending_per_session");
    reject(R"({"primary_label_ids":[1],"max_pending_per_session":4097})", Error::kInvalidRange,
           "/http1/max_pending_per_session");
    reject(R"({"primary_label_ids":[1],"max_header_bytes":1023})", Error::kInvalidRange, "/http1/max_header_bytes");
    reject(R"({"primary_label_ids":[1],"max_header_bytes":1048577})", Error::kInvalidRange, "/http1/max_header_bytes");
    reject(R"({"primary_label_ids":[1],"max_header_bytes":"1024"})", Error::kInvalidType, "/http1/max_header_bytes");
    for (const std::string key : {"save_uri_query", "request_labeling", "extra_headers"}) {
        for (const std::string value : {"null", "1", "\"false\""}) {
            reject("{\"primary_label_ids\":[1],\"" + key + "\":" + value + "}", Error::kInvalidType, "/http1/" + key);
        }
    }
    for (const std::string key : {"max_uri_bytes", "max_uri_query_bytes", "max_field_bytes"}) {
        for (const std::string value : {"0", "65537"}) {
            reject("{\"primary_label_ids\":[1],\"" + key + "\":" + value + "}", Error::kInvalidRange, "/http1/" + key);
        }
        reject("{\"primary_label_ids\":[1],\"" + key + "\":true}", Error::kInvalidType, "/http1/" + key);
    }
    npm::NpmHttp1Config enabled;
    assert(npm::ParseNpmHttp1Config(
               R"({"primary_label_ids":[1],"save_uri_query":true,"request_labeling":true,"extra_headers":true,)"
               R"("max_uri_bytes":1,"max_uri_query_bytes":65536,"max_field_bytes":8192})",
               &enabled)
               .error == Error::kNone);
    assert(enabled.save_uri_query && enabled.request_labeling && enabled.extra_headers);
    assert(enabled.max_uri_bytes == 1 && enabled.max_uri_query_bytes == 65536 && enabled.max_field_bytes == 8192);
    assert(!config.save_uri_query && !config.request_labeling && !config.extra_headers);
    assert(config.max_uri_bytes == 2048 && config.max_uri_query_bytes == 4096 && config.max_field_bytes == 4096);
    assert(npm::ParseNpmHttp1Config(R"({"primary_label_ids":[1],"save_uri_query":false})", &enabled).error ==
           Error::kNone);
    assert(!enabled.save_uri_query && enabled.max_uri_bytes == 2048 && enabled.max_uri_query_bytes == 4096);
    std::string labels_json = R"({"primary_label_ids":[)";
    for (uint32_t id = 1; id <= 257; ++id) {
        if (id != 1) labels_json += ',';
        labels_json += std::to_string(id);
    }
    labels_json += "]}";
    reject(labels_json, Error::kInvalidRange, "/http1/primary_label_ids");
    labels_json.erase(labels_json.rfind(",257"), 4);
    npm::NpmHttp1Config boundary;
    assert(npm::ParseNpmHttp1Config(labels_json, &boundary).error == Error::kNone);
    assert(boundary.primary_label_ids.size() == 256);
    std::string json = R"({"primary_label_ids":[1001],"response_timeout_ns":1000000,)"
                       R"("max_pending_per_session":4096,"max_header_bytes":1048576})";
    assert(npm::ParseNpmHttp1Config(json, &config).error == Error::kNone);
    json.assign(json.size(), 'x');
    assert(config.primary_label_ids == std::vector<uint32_t>{1001});
    assert(config.response_timeout_ns == 1'000'000 && config.max_pending_per_session == 4096);
    assert(config.max_header_bytes == 1048576);
    assert(npm::ParseNpmHttp1Config(R"({"primary_label_ids":[1001]})", &boundary).error == Error::kNone);
    assert(boundary.response_timeout_ns == 5'000'000'000 && boundary.max_pending_per_session == 128);
    assert(boundary.max_header_bytes == 65536);

    const auto plan = npm::NpmHttp1ModulePlan(config);
    assert(plan.module_id == "http1" && plan.input_mask == 1);
    assert(plan.requires_labeling && plan.requires_tcp_stream && plan.primary_label_ids == config.primary_label_ids);
    npm::NpmModuleCapabilities capabilities;
    capabilities.available_label_ids = {1001};
    using ContractError = npm::NpmProtocolContractError;
    assert(npm::ValidateNpmModulePlan(plan, capabilities).error == ContractError::kUnavailableCapability);
    capabilities.labeling_enabled = true;
    assert(npm::ValidateNpmModulePlan(plan, capabilities).error == ContractError::kUnavailableCapability);
    capabilities.labeling_available = true;
    assert(npm::ValidateNpmModulePlan(plan, capabilities).error == ContractError::kUnavailableCapability);
    capabilities.tcp_stream_available = true;
    assert(npm::ValidateNpmModulePlan(plan, capabilities).error == ContractError::kNone);
    capabilities.available_label_ids.clear();
    assert(npm::ValidateNpmModulePlan(plan, capabilities).error == ContractError::kInvalidLabelSelection);
    capabilities.available_label_ids = {1001};
    for (const auto& labels : std::vector<std::vector<uint32_t>>{{}, {0}, {1001, 1001}, {999}}) {
        auto invalid = plan;
        invalid.primary_label_ids = labels;
        assert(npm::ValidateNpmModulePlan(invalid, capabilities).error == ContractError::kInvalidLabelSelection);
    }
}

void TestSchemaAndRows() {
    const auto entity = npm::NpmHttp1TransactionEntityDescriptor(flowsql::packet::AddressFamily::kIPv4);
    using Error = npm::NpmProtocolContractError;
    assert(npm::ValidateNpmEntityDescriptor(entity).error == Error::kNone);
    assert(entity.entity_id == "http1_transaction_ipv4" && entity.module_id == "http1");
    assert(entity.schema_version == 1 && entity.revision_semantics == npm::NpmRevisionSemantics::kEvent);
    for (const auto& [key, value] : std::vector<std::pair<const char*, const char*>>{
             {"flowsql.entity", "http1_transaction_ipv4"},
             {"flowsql.schema_version", "1"},
             {"flowsql.timestamp_unit", "ns"},
             {"flowsql.revision_semantics", "event"},
             {"flowsql.measurement_scope", "single_capture_observed_packets"}}) {
        assert(entity.schema->metadata()->Get(key).ValueOrDie() == value);
    }
    const std::vector<std::tuple<const char*, arrow::Type::type, bool>> fields = {
        {"entity_instance_id", arrow::Type::UINT64, false},
        {"revision", arrow::Type::UINT64, false},
        {"observed_at", arrow::Type::INT64, false},
        {"is_final", arrow::Type::BOOL, false},
        {"session_id", arrow::Type::UINT64, false},
        {"observation_domain_id", arrow::Type::UINT64, false},
        {"a_ip", arrow::Type::UINT32, false},
        {"b_ip", arrow::Type::UINT32, false},
        {"a_port", arrow::Type::UINT16, false},
        {"b_port", arrow::Type::UINT16, false},
        {"outcome", arrow::Type::STRING, false},
        {"informational_count", arrow::Type::UINT32, false},
        {"informational_bytes", arrow::Type::UINT64, false},
        {"primary_label_id", arrow::Type::UINT32, true},
        {"request_label_id", arrow::Type::UINT32, true},
        {"request_label_status", arrow::Type::STRING, false},
        {"request_direction", arrow::Type::UINT8, true},
        {"response_direction", arrow::Type::UINT8, true},
        {"method", arrow::Type::STRING, true},
        {"status_code", arrow::Type::UINT16, true},
        {"target_form", arrow::Type::STRING, true},
        {"authority_source", arrow::Type::STRING, true},
        {"request_port", arrow::Type::UINT16, true},
        {"request_version", arrow::Type::STRING, true},
        {"response_version", arrow::Type::STRING, true},
        {"request_content_length", arrow::Type::UINT64, true},
        {"response_content_length", arrow::Type::UINT64, true},
        {"request_framing", arrow::Type::STRING, true},
        {"response_framing", arrow::Type::STRING, true},
        {"request_headers_at_ns", arrow::Type::INT64, true},
        {"response_headers_at_ns", arrow::Type::INT64, true},
        {"latency_ns", arrow::Type::INT64, true},
        {"incomplete_reason", arrow::Type::STRING, true},
        {"uri", arrow::Type::STRING, true},
        {"uri_status", arrow::Type::STRING, false},
        {"uri_length", arrow::Type::UINT64, true},
        {"uri_query", arrow::Type::STRING, true},
        {"uri_query_status", arrow::Type::STRING, false},
        {"uri_query_length", arrow::Type::UINT64, true},
        {"host", arrow::Type::STRING, true},
        {"host_status", arrow::Type::STRING, false},
        {"host_length", arrow::Type::UINT64, true},
        {"request_host", arrow::Type::STRING, true},
        {"request_host_status", arrow::Type::STRING, false},
        {"request_host_length", arrow::Type::UINT64, true},
        {"user_agent", arrow::Type::STRING, true},
        {"user_agent_status", arrow::Type::STRING, false},
        {"user_agent_length", arrow::Type::UINT64, true},
        {"referer", arrow::Type::STRING, true},
        {"referer_status", arrow::Type::STRING, false},
        {"referer_length", arrow::Type::UINT64, true},
        {"request_content_type", arrow::Type::STRING, true},
        {"request_content_type_status", arrow::Type::STRING, false},
        {"request_content_type_length", arrow::Type::UINT64, true},
        {"request_content_encoding", arrow::Type::STRING, true},
        {"request_content_encoding_status", arrow::Type::STRING, false},
        {"request_content_encoding_length", arrow::Type::UINT64, true},
        {"response_content_type", arrow::Type::STRING, true},
        {"response_content_type_status", arrow::Type::STRING, false},
        {"response_content_type_length", arrow::Type::UINT64, true},
        {"response_content_encoding", arrow::Type::STRING, true},
        {"response_content_encoding_status", arrow::Type::STRING, false},
        {"response_content_encoding_length", arrow::Type::UINT64, true},
        {"server", arrow::Type::STRING, true},
        {"server_status", arrow::Type::STRING, false},
        {"server_length", arrow::Type::UINT64, true},
        {"request_header_bytes", arrow::Type::UINT64, true},
        {"request_body_bytes", arrow::Type::UINT64, true},
        {"request_message_bytes", arrow::Type::UINT64, true},
        {"request_complete", arrow::Type::BOOL, true},
        {"request_times_known", arrow::Type::BOOL, true},
        {"request_start_at_ns", arrow::Type::INT64, true},
        {"request_last_at_ns", arrow::Type::INT64, true},
        {"request_end_at_ns", arrow::Type::INT64, true},
        {"request_duration_ns", arrow::Type::INT64, true},
        {"response_header_bytes", arrow::Type::UINT64, true},
        {"response_body_bytes", arrow::Type::UINT64, true},
        {"response_message_bytes", arrow::Type::UINT64, true},
        {"response_complete", arrow::Type::BOOL, true},
        {"response_times_known", arrow::Type::BOOL, true},
        {"response_start_at_ns", arrow::Type::INT64, true},
        {"response_last_at_ns", arrow::Type::INT64, true},
        {"response_end_at_ns", arrow::Type::INT64, true},
        {"response_duration_ns", arrow::Type::INT64, true},
        {"transaction_duration_ns", arrow::Type::INT64, true},
        {"response_wait_ns", arrow::Type::INT64, true},
    };
    assert(entity.schema->num_fields() == static_cast<int>(fields.size()));
    std::vector<std::shared_ptr<arrow::Array>> columns;
    for (size_t index = 0; index < fields.size(); ++index) {
        const auto& [name, type, nullable] = fields[index];
        const auto& field = entity.schema->field(static_cast<int>(index));
        assert(field->name() == name && field->type()->id() == type && field->nullable() == nullable);
        if (nullable) {
            columns.push_back(arrow::MakeArrayOfNull(field->type(), 1).ValueOrDie());
        } else if (type == arrow::Type::UINT64) {
            columns.push_back(Values<arrow::UInt64Builder, uint64_t>({1}));
        } else if (type == arrow::Type::INT64) {
            columns.push_back(Values<arrow::Int64Builder, int64_t>({100}));
        } else if (type == arrow::Type::BOOL) {
            columns.push_back(Values<arrow::BooleanBuilder, bool>({true}));
        } else if (type == arrow::Type::UINT16) {
            columns.push_back(Values<arrow::UInt16Builder, uint16_t>({80}));
        } else if (type == arrow::Type::UINT32) {
            columns.push_back(Values<arrow::UInt32Builder, uint32_t>({0}));
        } else {
            columns.push_back(Values<arrow::StringBuilder, std::string>({std::string("x")}));
        }
    }
    auto rows = arrow::RecordBatch::Make(entity.schema, 1, columns);
    assert(npm::ValidateNpmEntityRows("http1", entity, *rows).error == Error::kNone);
    columns[0] = Values<arrow::UInt64Builder, uint64_t>({0});
    assert(npm::ValidateNpmEntityRows("http1", entity, *arrow::RecordBatch::Make(entity.schema, 1, columns)).error ==
           Error::kInvalidRows);
    columns[0] = Values<arrow::UInt64Builder, uint64_t>({1});
    columns[1] = Values<arrow::UInt64Builder, uint64_t>({2});
    assert(npm::ValidateNpmEntityRows("http1", entity, *arrow::RecordBatch::Make(entity.schema, 1, columns)).error ==
           Error::kInvalidRows);
    columns[1] = Values<arrow::UInt64Builder, uint64_t>({1});
    columns[3] = Values<arrow::BooleanBuilder, bool>({false});
    assert(npm::ValidateNpmEntityRows("http1", entity, *arrow::RecordBatch::Make(entity.schema, 1, columns)).error ==
           Error::kInvalidRows);
}

}  // namespace

int main() {
    TestOwnedInternalState();
    TestConfigAndPlan();
    TestSchemaAndRows();
}
