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
#include "../test_npm_basic/npm_tls_test_fixture.h"

#include <algorithm>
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
                                   const std::string& payload, uint16_t server_port, bool ipv6) {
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
    if (ipv6) {
        std::vector<uint8_t> next(54, 0);
        std::copy_n(packet.begin(), 14, next.begin());
        next[12] = 0x86;
        next[13] = 0xdd;
        next[14] = 0x60;
        const uint16_t length = static_cast<uint16_t>(20 + payload.size());
        next[18] = length >> 8;
        next[19] = length;
        next[20] = 6;
        next[21] = 64;
        next[22] = next[38] = 0x20;
        next[23] = next[39] = 1;
        next[24] = next[40] = 0x0d;
        next[25] = next[41] = 0xb8;
        next[37] = from_server ? 2 : 1;
        next[53] = from_server ? 1 : 2;
        next.insert(next.end(), packet.begin() + 34, packet.end());
        return next;
    }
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
    namespace f = npm::test;
    for (bool ipv6 : {false, true})
        for (bool tls13 : {false, true}) {
            const uint16_t port = tls13 ? 444 : 443;
            const auto client = f::Record(22, f::Client(tls13));
            const auto server =
                f::Record(22, f::Server(tls13) + (tls13 ? std::string{} : f::Message(11, f::Certificate(f::Leaf())))) +
                (tls13 ? std::string{} : f::Record(20, std::string(1, 1)));
            add(Packet(false, 0x02, 100, 0, "", port, ipv6));
            add(Packet(true, 0x12, 200, 101, "", port, ipv6));
            add(Packet(false, 0x10, 101, 201, "", port, ipv6));
            add(Packet(false, 0x18, 101, 201, client, port, ipv6));
            add(Packet(true, 0x18, 201, 101 + client.size(), server, port, ipv6));
        }
}
}  // namespace
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    char temporary[] = "/tmp/flowsql_scheduler_tls_XXXXXX";
    assert(mkdtemp(temporary));
    const std::string root = temporary;
    Capture(root + "/tls.pcap");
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
  rules:
    - {id: web-flow, label_id: 1001, direction: bidirectional, match_all: true}
)YAML";
    std::string encoded(4 * ((rules.size() + 2) / 3), '\0');
    assert(EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()),
                           reinterpret_cast<const unsigned char*>(rules.data()), rules.size()) == int(encoded.size()));
    const auto publication =
        "{\"name\":\"tls-e2e\",\"expected_current_revision\":0,\"format\":\"yaml\","
        "\"schema_id\":\"flowsql.io/flow-labeling\",\"content_base64\":\"" +
        encoded + "\"}";
    assert(publish("/channels/config/publish", publication, response) == 0);
    const auto add = Route(loader, "/channels/stream/add");
    assert(add("/channels/stream/add",
               "{\"type\":\"pcapfile\",\"name\":\"tls\",\"role\":\"source\",\"options\":{\"path\":\"" + root +
                   "/tls.pcap\",\"format\":\"pcap\",\"batch_packets\":1}}",
               response) == 0);
    const auto execute = Route(loader, "/scheduler/batch/execute");
    auto query = [&](const std::string& sql) {
        const int result = execute("/scheduler/batch/execute", Sql(sql + " INTO dataframe.tls_result"), response);
        if (result) std::fprintf(stderr, "%s\n", response.c_str());
        assert(result == 0);
        auto channel = std::dynamic_pointer_cast<IDataFrameChannel>(registry->Get("tls_result"));
        assert(channel);
        DataFrame frame;
        assert(channel->Read(&frame) == 0);
        auto batch = frame.ToArrow();
        assert(batch && registry->Unregister("tls_result") == 0);
        return batch;
    };
    for (int mode = 0; mode < 5; ++mode) {
        const bool fingerprint = mode == 4 || (mode & 1);
        const bool certificate = mode == 4 || (mode & 2);
        const bool save = mode == 4;
        const auto parameters =
            std::string(
                R"({"schema_version":1,"core":{"labeling":"config.tls-e2e@1"},"tls":{"primary_label_ids":[1001],"fingerprints":)") +
            (fingerprint ? "true" : "false") + ",\"extract_server_certificate\":" + (certificate ? "true" : "false") +
            ",\"save_fingerprint_text\":" + (save ? "true" : "false") + "}}";
        for (bool ipv6 : {false, true}) {
            const auto family = ipv6 ? packet::AddressFamily::kIPv6 : packet::AddressFamily::kIPv4;
            const std::string entity = ipv6 ? "tls_handshake_ipv6" : "tls_handshake_ipv4";
            const auto descriptor = npm::NpmTlsHandshakeEntityDescriptor(family);
            const auto sql =
                "SELECT * FROM pcapfile.tls USING npm.basic WITH input_namespace='pcapfile.tls',source_domains='0:77',"
                "features='tls,labeling',observing='" +
                entity + "',parameters='" + parameters + "'";
            const auto batch = query(sql);
            assert(batch->num_rows() == 2 && batch->num_columns() == 52 &&
                   batch->schema()->Equals(*descriptor.schema, true));
            auto text = [&](const char* name, int row) {
                return std::static_pointer_cast<arrow::StringArray>(batch->GetColumnByName(name))->GetString(row);
            };
            for (int row = 0; row < 2; ++row) {
                assert(std::static_pointer_cast<arrow::UInt32Array>(batch->GetColumnByName("primary_label_id"))
                           ->Value(row) == 1001);
                assert(text("ja3_status", row) == (fingerprint ? "complete" : "disabled"));
                assert(text("ja3s_status", row) == (fingerprint ? "complete" : "disabled"));
                assert(text("ja3_text_status", row) == (save ? "complete" : "not_saved"));
                assert(batch->GetColumnByName("ja3")->IsNull(row) == !fingerprint);
                assert(batch->GetColumnByName("ja3_text")->IsNull(row) == !save);
                const auto version =
                    std::static_pointer_cast<arrow::UInt16Array>(batch->GetColumnByName("selected_version"))
                        ->Value(row);
                const bool visible = certificate && version == 0x303;
                assert(text("server_certificate_status", row) ==
                       (!certificate ? "disabled" : (visible ? "complete" : "encrypted")));
                assert(batch->GetColumnByName("server_leaf_sha256")->IsNull(row) == !visible);
                if (visible) {
                    assert(text("server_leaf_sha256", row) == npm::test::kLeafSha256);
                    assert(std::static_pointer_cast<arrow::Int64Array>(
                               batch->GetColumnByName("server_leaf_not_after_unix_s"))
                               ->Value(row) == npm::test::kLeafAfter);
                }
            }
            assert(execute("/scheduler/batch/execute", Sql(sql + " INTO sqlite.local"), response) == 0);
            rapidjson::Document completed;
            completed.Parse(response.c_str());
            assert(!completed.HasParseError() && completed["result"]["rows_written"].GetInt64() == 4);
            const std::string run = completed["result"]["run_id"].GetString();
            for (const char* relation : {"history", "latest", "final"}) {
                const auto rows = query("SELECT * FROM sqlite.local.npm_" + entity + "_" + relation +
                                        " WHERE __npm_run_id='" + run + "' ORDER BY b_port");
                assert(rows->num_rows() == 2 && rows->num_columns() == 55);
                for (const auto& field : descriptor.schema->fields()) assert(rows->GetColumnByName(field->name()));
                // Compare every added field, including NULLs and Int64 dates, through actual SQLite storage.
                for (int row = 0; row < 2; ++row)
                    for (int col = 25; col < 52; ++col) {
                        const auto name = descriptor.schema->field(col)->name();
                        const auto lhs = rows->GetColumnByName(name)->GetScalar(row).ValueOrDie();
                        const auto rhs = batch->GetColumnByName(name)->GetScalar(row).ValueOrDie();
                        assert(lhs->is_valid == rhs->is_valid && lhs->ToString() == rhs->ToString());
                    }
            }
            const auto base = " FROM sqlite.local.npm_" + entity + "_final WHERE __npm_run_id='" + run + "'";
            if (fingerprint) {
                const auto grouped = query("SELECT ja3,ja3s,COUNT(*) AS sessions" + base + " GROUP BY ja3,ja3s");
                assert(grouped->num_rows() == 2);
                for (int row = 0; row < 2; ++row)
                    assert(grouped->GetColumnByName("sessions")->GetScalar(row).ValueOrDie()->ToString() == "1");
            }
            const auto expired =
                query("SELECT server_leaf_sha256" + base +
                      " AND server_certificate_status='complete' AND server_leaf_validity_status='complete' AND "
                      "server_leaf_not_after_unix_s < 2556144000");
            assert(expired->num_rows() == (certificate ? 1 : 0));
        }
    }
    std::puts(
        "[PASS] real dual-stack PCAP/Scheduler/labeling/SQLite: 52 columns, four switch combinations, saved text, "
        "history/latest/final values, fingerprint aggregation and explicit-time certificate queries");
}
