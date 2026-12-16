// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <arrow/api.h>
#include <framework/core/dataframe.h>
#include <framework/interfaces/ibinaddon_host.h>
#include <framework/interfaces/ichannel_registry.h>
#include <framework/interfaces/idataframe_channel.h>
#include <framework/interfaces/irouter_handle.h>
#include <openssl/evp.h>
#include <operators/npm_basic/npm_family_result_contract.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <unistd.h>
#include <common/loader.hpp>

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace flowsql;
namespace {
class PluginOwner {
 public:
    PluginOwner() : loader(PluginLoader::Single()) {}
    ~PluginOwner() {
        loader->StopAll();
        assert(loader->Unload() == 0);
    }
    PluginLoader* loader;
};
fnRouterHandler Route(PluginLoader* loader, const char* uri) {
    fnRouterHandler handler;
    loader->Traverse(IID_ROUTER_HANDLE, [&](void* value) {
        static_cast<IRouterHandle*>(value)->EnumRoutes([&](const RouteItem& route) {
            if (route.method == "POST" && route.uri == uri) handler = route.handler;
        });
        return handler ? -1 : 0;
    });
    assert(handler);
    return handler;
}
std::string Sql(const std::string& statement) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("sql");
    writer.String(statement.c_str());
    writer.EndObject();
    return buffer.GetString();
}
void Little(std::ofstream& file, uint32_t value, int count = 4) {
    for (int i = 0; i < count; ++i) file.put(static_cast<char>(value >> (i * 8)));
}
static std::vector<uint8_t> Packet(bool from_server, uint8_t flags, uint32_t sequence, uint32_t acknowledgement,
                                   const std::string& payload, uint16_t server_port = 80) {
    std::vector<uint8_t> packet = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0x08, 0x00, 0x45, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x40, 0x06, 0x00, 0x00, 0xc0, 0x00, 0x02, 0x01, 0xc6, 0x33, 0x64, 0x02, 0xaf, 0xc8,
        0x00, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const uint16_t ip_length = static_cast<uint16_t>(40 + payload.size());
    packet[16] = static_cast<uint8_t>(ip_length >> 8);
    packet[17] = static_cast<uint8_t>(ip_length);
    packet[36] = static_cast<uint8_t>(server_port >> 8);
    packet[37] = static_cast<uint8_t>(server_port);
    if (from_server) {
        for (size_t index = 0; index < 4; ++index) std::swap(packet[26 + index], packet[30 + index]);
        std::swap(packet[34], packet[36]);
        std::swap(packet[35], packet[37]);
    }
    for (int index = 0; index < 4; ++index) {
        packet[38 + index] = static_cast<uint8_t>(sequence >> (24 - 8 * index));
        packet[42 + index] = static_cast<uint8_t>(acknowledgement >> (24 - 8 * index));
    }
    packet[47] = flags;
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

void Capture(const std::string& path) {
    std::ofstream file(path, std::ios::binary);
    assert(file);
    Little(file, 0xa1b2c3d4);
    Little(file, 2, 2);
    Little(file, 4, 2);
    Little(file, 0);
    Little(file, 0);
    Little(file, 65535);
    Little(file, 1);
    uint32_t usec = 0;
    auto add = [&](const std::vector<uint8_t>& packet) {
        Little(file, 1);
        Little(file, usec);
        Little(file, packet.size());
        Little(file, packet.size());
        file.write(reinterpret_cast<const char*>(packet.data()), packet.size());
        usec += 100;
    };
    const std::string ua = "prefix" + std::string(100, 'a') + "needle";
    const std::string requests = "GET /orders?id=1&tail HTTP/1.1\r\nHost: EXAMPLE.test:80\r\nUser-Agent: " + ua +
                                 "\r\n\r\nGET /orders?id=2 HTTP/1.1\r\nHost: EXAMPLE.test:80\r\nUser-Agent: " + ua +
                                 "\r\n\r\n";
    add(Packet(false, 0x02, 100, 0, ""));
    add(Packet(true, 0x12, 200, 101, ""));
    add(Packet(false, 0x10, 101, 201, ""));
    add(Packet(false, 0x18, 101, 201, requests));
    add(Packet(true, 0x18, 201, 101 + requests.size(),
               "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\nHTTP/1.1 201 OK\r\nContent-Length: 0\r\n\r\n"));
}
}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    char temporary[] = "/tmp/flowsql_scheduler_http1_XXXXXX";
    assert(mkdtemp(temporary));
    const std::string root = temporary;
    Capture(root + "/http.pcap");
    PluginOwner owner;
    auto* loader = owner.loader;
    const char* libraries[]{CONFIG_PLUGIN_PATH,      DATABASE_PLUGIN_PATH, BUILTIN_PLUGIN_PATH,
                            CATALOG_PLUGIN_PATH,     NPI_PLUGIN_PATH,      PCAPFILE_PLUGIN_PATH,
                            SCHEDULER_PLUGIN_PATH,   BINADDON_PLUGIN_PATH, FLOW_LABELING_PLUGIN_PATH,
                            NPM_METADATA_PLUGIN_PATH};
    const auto config = "db_path=" + root + "/config.db";
    const auto database = "type=sqlite;name=local;path=" + root + "/results.db";
    const auto catalog = "data_dir=" + root + "/frames;operator_db_path=" + root + "/catalog.db";
    const auto npi = std::string("{\"ldfile\":\"") + FLOWSQL_NPI_PROTOCOLS_PATH + "\",\"concurrency\":2}";
    const auto binaddon = "operator_db_path=" + root + "/catalog.db;upload_dir=" + root + "/uploads";
    const char* options[]{config.c_str(), database.c_str(), nullptr,          catalog.c_str(), npi.c_str(),
                          nullptr,        nullptr,          binaddon.c_str(), nullptr,         nullptr};
    assert(loader->Load(".", libraries, options, std::size(libraries)) == 0);
    assert(loader->StartAll() == 0);
    auto* host = static_cast<IBinAddonHost*>(loader->First(IID_BINADDON_HOST));
    auto* registry = static_cast<IChannelRegistry*>(loader->First(IID_CHANNEL_REGISTRY));
    assert(host && registry);
    std::filesystem::copy_file(NPM_BASIC_PLUGIN_PATH, root + "/npm.so");
    std::string response;
    assert(host->UploadCppPlugin("npm.so", root + "/npm.so", response) == 0);
    rapidjson::Document uploaded;
    uploaded.Parse(response.c_str());
    assert(!uploaded.HasParseError() && uploaded.HasMember("plugin_id"));
    assert(host->ActivateCppPlugin(uploaded["plugin_id"].GetString(), response) == 0);
    const auto publish = Route(loader, "/channels/config/publish");
    const std::string rules = R"YAML(api_version: flowsql.io/flow-labeling
kind: FlowLabelingSet
spec:
  engine:
    type: dpdk-acl
    categories: 1
    algorithm: scalar
    numa_socket_id: any
    max_runtime_bytes: 4194304
    limits:
      max_labels: 16
      max_logical_rules: 16
      max_compiled_rules: 32
      max_expanded_fields: 64
      reject_duplicate_label_priorities: true
  labels:
    - {id: 1001, priority: 10, name: web, scope: flow}
    - {id: 2001, priority: 30, name: query, scope: http_request}
    - {id: 2002, priority: 20, name: orders, scope: http_request}
  rules:
    - {id: web-flow, label_id: 1001, direction: bidirectional, match_all: true}
    - id: query-request
      label_id: 2001
      matches:
        - {field: flow.primary_label_id, op: eq, value: 1001}
        - {field: http.request.uri_query, op: contains, value: tail}
    - id: orders-request
      label_id: 2002
      matches:
        - {field: http.request.uri, op: prefix, value: /orders}
        - {field: http.request.user_agent, op: contains, value: needle}
)YAML";
    std::string encoded(4 * ((rules.size() + 2) / 3), '\0');
    assert(EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()),
                           reinterpret_cast<const unsigned char*>(rules.data()), rules.size()) == int(encoded.size()));
    const auto publication =
        "{\"name\":\"http1-e2e\",\"expected_current_revision\":0,\"format\":\"yaml\","
        "\"schema_id\":\"flowsql.io/flow-labeling\",\"content_base64\":\"" +
        encoded + "\"}";
    assert(publish("/channels/config/publish", publication, response) == 0);
    const auto add = Route(loader, "/channels/stream/add");
    assert(add("/channels/stream/add",
               "{\"type\":\"pcapfile\",\"name\":\"http1\",\"role\":\"source\",\"options\":{\"path\":\"" + root +
                   "/http.pcap\",\"format\":\"pcap\",\"batch_packets\":1}}",
               response) == 0);
    const auto execute = Route(loader, "/scheduler/batch/execute");
    auto query = [&](const std::string& sql) {
        const int result = execute("/scheduler/batch/execute", Sql(sql + " INTO dataframe.http_result"), response);
        if (result) std::fprintf(stderr, "%s\n", response.c_str());
        assert(result == 0);
        auto channel = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("http_result"));
        assert(channel);
        DataFrame frame;
        assert(channel->Read(&frame) == 0);
        auto batch = frame.ToArrow();
        assert(batch && registry->Unregister("http_result") == 0);
        return batch;
    };
    for (bool save : {false, true}) {
        const auto parameters =
            std::string(
                R"({"schema_version":1,"core":{"labeling":"config.http1-e2e@1"},"http1":{"primary_label_ids":[1001],"request_labeling":true,"save_uri_query":)") +
            (save ? "true" : "false") + ",\"max_uri_query_bytes\":4,\"max_field_bytes\":16}}";
        const auto sql =
            "SELECT * FROM pcapfile.http1 USING npm.basic WITH input_namespace='pcapfile.http1',"
            "source_domains='0:77',features='http1,labeling',observing='http1_transaction_ipv4',parameters='" +
            parameters + "'";
        {
            const auto batch = query(sql);
            assert(batch->num_rows() == 2);
            assert(batch->schema()->Equals(
                *npm::NpmHttp1TransactionEntityDescriptor(packet::AddressFamily::kIPv4).schema, true));
            const auto uri = std::static_pointer_cast<arrow::StringArray>(batch->GetColumnByName("uri"));
            const auto query = std::static_pointer_cast<arrow::StringArray>(batch->GetColumnByName("uri_query"));
            const auto state = std::static_pointer_cast<arrow::StringArray>(batch->GetColumnByName("uri_query_status"));
            const auto labels =
                std::static_pointer_cast<arrow::UInt32Array>(batch->GetColumnByName("request_label_id"));
            const auto latency = std::static_pointer_cast<arrow::Int64Array>(batch->GetColumnByName("latency_ns"));
            for (int i = 0; i < 2; ++i) {
                assert(uri->GetString(i) == "/orders");
                assert(labels->Value(i) == uint32_t(2001 + i));
                assert(latency->Value(i) == 100000);
                assert(query->IsNull(i) == !save);
                assert(state->GetString(i) == (save ? (i ? "complete" : "truncated") : "not_saved"));
                if (save) assert(query->GetString(i) == (i ? "id=2" : "id=1"));
            }
        }
        assert(execute("/scheduler/batch/execute", Sql(sql + " INTO sqlite.local"), response) == 0);
        rapidjson::Document completed;
        completed.Parse(response.c_str());
        assert(!completed.HasParseError() && completed["result"]["rows_written"].GetInt64() == 2);
        const std::string run_id = completed["result"]["run_id"].GetString();
        for (const char* relation : {"history", "latest", "final"}) {
            const auto rows = query("SELECT * FROM sqlite.local.npm_http1_transaction_ipv4_" + std::string(relation) +
                                    " WHERE __npm_run_id='" + run_id + "' AND uri='/orders'");
            assert(rows->num_rows() == 2);
            for (const auto& field :
                 npm::NpmHttp1TransactionEntityDescriptor(packet::AddressFamily::kIPv4).schema->fields())
                assert(rows->GetColumnByName(field->name()));
        }
        const auto grouped = query(
            "SELECT uri,COUNT(*) AS requests FROM sqlite.local.npm_http1_transaction_ipv4_final WHERE __npm_run_id='" +
            run_id + "' GROUP BY uri");
        assert(grouped->num_rows() == 1);
        assert(std::static_pointer_cast<arrow::StringArray>(grouped->GetColumnByName("uri"))->GetString(0) ==
               "/orders");
        assert(grouped->GetColumnByName("requests")->GetScalar(0).ValueOrDie()->ToString() == "2");
    }
    std::puts(
        "[PASS] real PCAP/Scheduler/Labeling/NPM/SQLite: 86 columns, per-request labels, query modes, URI WHERE/GROUP "
        "BY");
    return 0;
}
