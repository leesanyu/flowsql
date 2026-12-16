// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include <services/gateway/config.h>
#include <unistd.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace {

constexpr const char* kUploadRoot = "./uploads";
constexpr const char* kNpiPlugin = "libflowsql_npi.so";
constexpr const char* kPcapFilePlugin = "libflowsql_pcapfile.so";
constexpr const char* kConfigChannelPlugin = "libflowsql_config_channel.so";
constexpr const char* kKafkaPlugin = "libflowsql_kafka.so";
constexpr const char* kFlowLabelingPlugin = "libflowsql_flow_labeling.so";
constexpr const char* kFlowLabelingOption = "eal_memory_mib=512";
constexpr const char* kNpmBasicPlugin = "libflowsql_npm_basic.so";
constexpr const char* kSchedulerPlugin = "libflowsql_scheduler.so";
constexpr const char* kCatalogPlugin = "libflowsql_catalog.so";
constexpr const char* kBinAddonPlugin = "libflowsql_binaddon.so";
constexpr const char* kNpiOption = "{\"ldfile\":\"./config/protocols.yml\"}";
constexpr const char* kPcapFileOption = "db_path=./meta/flowsql_meta.db";
constexpr const char* kConfigChannelOption = "db_path=./meta/flowsql_meta.db";
constexpr const char* kCatalogOption = "data_dir=./dataframes;operator_db_path=./meta/flowsql_meta.db";
constexpr const char* kSingleCatalogOption =
    "data_dir=./dataframes;operator_db_path=./meta/flowsql_meta.db;"
    "exploration_shared_dir=/var/tmp/flowsql/exploration-shared";
constexpr const char* kBinAddonOption = "operator_db_path=./meta/flowsql_meta.db;upload_dir=./uploads/binaddon";

bool Expect(bool condition, const std::string& message) {
    if (condition) return true;
    std::cerr << "FAILED: " << message << '\n';
    return false;
}

const flowsql::gateway::ServiceConfig* FindService(const flowsql::gateway::GatewayConfig& config,
                                                   const std::string& name) {
    const auto it = std::find_if(config.services.begin(), config.services.end(),
                                 [&](const auto& service) { return service.name == name; });
    return it == config.services.end() ? nullptr : &*it;
}

const std::string* FindPlugin(const flowsql::gateway::ServiceConfig& service, const std::string& library) {
    const auto it = std::find_if(service.plugins.begin(), service.plugins.end(), [&](const auto& plugin) {
        return plugin == library || plugin.rfind(library + ":", 0) == 0;
    });
    return it == service.plugins.end() ? nullptr : &*it;
}

std::string PluginOption(const std::string& plugin) {
    const size_t colon = plugin.find(':');
    return colon == std::string::npos ? std::string() : plugin.substr(colon + 1);
}

bool ExpectSchedulerRuntime(const flowsql::gateway::ServiceConfig& service, const std::string& deployment,
                            const std::string& catalog_option) {
    bool ok = true;
    const std::string* kafka = FindPlugin(service, kKafkaPlugin);
    ok = Expect(kafka && PluginOption(*kafka) == "{}",
                deployment + " must enable the shared default Kafka deployment") &&
         ok;
    const std::string* npi = FindPlugin(service, kNpiPlugin);
    ok = Expect(npi != nullptr, deployment + " Scheduler process must load NPI") && ok;
    if (npi) {
        ok = Expect(PluginOption(*npi) == kNpiOption, deployment + " must preserve the complete NPI JSON option") && ok;
    }
    const std::string* pcapfile = FindPlugin(service, kPcapFilePlugin);
    ok = Expect(pcapfile != nullptr, deployment + " Scheduler process must load the pcapfile provider") && ok;
    if (pcapfile) {
        ok = Expect(PluginOption(*pcapfile) == kPcapFileOption,
                    deployment + " pcapfile must persist in the runtime meta database") &&
             ok;
    }
    ok = Expect(FindPlugin(service, "libflowsql_npm_metadata.so") != nullptr, deployment + " needs NPM metadata") && ok;
    const std::string* config_channel = FindPlugin(service, kConfigChannelPlugin);
    ok = Expect(config_channel != nullptr, deployment + " Scheduler process must load the Config Channel provider") &&
         ok;
    if (config_channel) {
        ok = Expect(PluginOption(*config_channel) == kConfigChannelOption,
                    deployment + " Config Channel must persist in the runtime meta database") &&
             ok;
    }
    const std::string* npm_basic = FindPlugin(service, kNpmBasicPlugin);
    ok = Expect(npm_basic == nullptr, deployment + " must not statically load the npm.basic operator plugin") && ok;
    const std::string* flow_labeling = FindPlugin(service, kFlowLabelingPlugin);
    ok = Expect(flow_labeling != nullptr, deployment + " Scheduler process must load Flow Labeling") && ok;
    if (flow_labeling) {
        ok = Expect(PluginOption(*flow_labeling) == kFlowLabelingOption,
                    deployment + " Flow Labeling must set the process EAL default explicitly") &&
             ok;
    }
    const std::string* catalog = FindPlugin(service, kCatalogPlugin);
    ok = Expect(catalog != nullptr, deployment + " Scheduler process must load Catalog") && ok;
    if (catalog) {
        ok = Expect(PluginOption(*catalog) == catalog_option,
                    deployment + " Catalog must use the shared operator metadata database") &&
             ok;
    }
    const std::string* binaddon = FindPlugin(service, kBinAddonPlugin);
    ok = Expect(binaddon != nullptr, deployment + " Scheduler process must load BinAddon") && ok;
    if (binaddon) {
        ok = Expect(PluginOption(*binaddon) == kBinAddonOption,
                    deployment + " BinAddon must share operator metadata and persist uploaded plugins") &&
             ok;
    }
    const auto plugin_index = [&](const char* library) {
        return static_cast<size_t>(
            std::distance(service.plugins.begin(),
                          std::find_if(service.plugins.begin(), service.plugins.end(), [&](const auto& plugin) {
                              return plugin == library || plugin.rfind(std::string(library) + ":", 0) == 0;
                          })));
    };
    const size_t npi_index = plugin_index(kNpiPlugin);
    const size_t pcapfile_index = plugin_index(kPcapFilePlugin);
    const size_t config_channel_index = plugin_index(kConfigChannelPlugin);
    const size_t flow_labeling_index = plugin_index(kFlowLabelingPlugin);
    const size_t scheduler_index = plugin_index(kSchedulerPlugin);
    const size_t catalog_index = plugin_index(kCatalogPlugin);
    const size_t binaddon_index = plugin_index(kBinAddonPlugin);
    ok = Expect(npi_index < pcapfile_index && pcapfile_index < config_channel_index &&
                    config_channel_index < flow_labeling_index && flow_labeling_index < scheduler_index &&
                    scheduler_index < catalog_index && catalog_index < binaddon_index &&
                    binaddon_index < service.plugins.size(),
                deployment +
                    " must register Config Channel and Flow Labeling before Scheduler, then publish Catalog before "
                    "BinAddon") &&
         ok;
    return ok;
}

bool ExpectWebEntryOptions(const flowsql::gateway::ServiceConfig& service, const std::string& deployment) {
    const std::string* web = FindPlugin(service, "libflowsql_web.so");
    bool ok = Expect(web != nullptr, deployment + " must load Web");
    if (!web) return false;

    const std::string option = PluginOption(*web);
    ok = Expect(option.find("port=8081;") != std::string::npos,
                deployment + " must preserve the main Web entry on port 8081") &&
         ok;
    ok = Expect(option.find("workspace_upstream=http://127.0.0.1:18818") != std::string::npos,
                deployment + " must connect the main Web entry to the diagnosis workspace") &&
         ok;
    ok = Expect(option.find("upload_dir=" + std::string(kUploadRoot)) != std::string::npos,
                deployment + " Web must use the runtime-relative upload root") &&
         ok;
    ok = Expect(option.find("upload_dir=/tmp/") == std::string::npos,
                deployment + " Web must not persist managed captures in temporary storage") &&
         ok;
    return ok;
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

bool TestPluginObjectContract() {
    char name[] = "/tmp/flowsql-plugin-config-XXXXXX";
    const int fd = mkstemp(name);
    if (fd < 0) return false;
    close(fd);
    const auto parse = [&](const std::string& yaml, flowsql::gateway::GatewayConfig* config) {
        {
            std::ofstream out(name);
            out << yaml;
        }
        return flowsql::gateway::LoadConfig(name, config);
    };
    flowsql::gateway::GatewayConfig config;
    bool ok = Expect(parse(R"YAML(services:
  - name: scheduler
    plugins:
      - name: libexample.so
        option: 'mode=current'
        databases:
          - type: sqlite
            name: demo
            path: ':memory:'
)YAML",
                           &config) == 0,
                     "plugin objects must parse");
    if (ok) {
        ok = Expect(config.services.size() == 1 && config.services[0].plugins.size() == 1 &&
                        config.services[0].plugins[0] == "libexample.so:mode=current" &&
                        config.services[0].databases.size() == 1 &&
                        config.services[0].databases[0].params.at("path") == ":memory:",
                    "plugin object options and database definitions must be preserved") &&
             ok;
    }
    for (const std::string& plugins :
         {"[libexample.so]", "[{name: libexample.so}, libold.so]", "[{option: missing-name}]", "[{name: ''}]", "[[]]",
          "{name: libexample.so}", "[{name: libexample.so, databases: wrong}]"}) {
        flowsql::gateway::GatewayConfig invalid;
        ok = Expect(parse("services:\n  - name: invalid\n    plugins: " + plugins + "\n", &invalid) != 0,
                    "invalid plugin configuration must fail") &&
             ok;
    }
    unlink(name);
    return ok;
}

bool TestSingleProcessConfig() {
    flowsql::gateway::GatewayConfig config;
    bool ok = Expect(flowsql::gateway::LoadConfig(FLOWSQL_DEPLOY_SINGLE_PATH, &config) == 0,
                     "single-process deployment YAML must parse");
    const auto* all = FindService(config, "all");
    ok = Expect(all != nullptr, "single-process deployment must contain the all service") && ok;
    if (!all) return false;
    const bool providers_ok = ExpectSchedulerRuntime(*all, "single-process deployment", kSingleCatalogOption);
    const bool web_ok = ExpectWebEntryOptions(*all, "single-process deployment");
    return providers_ok && web_ok && ok;
}

bool TestGuardianConfig() {
    flowsql::gateway::GatewayConfig config;
    bool ok = Expect(flowsql::gateway::LoadConfig(FLOWSQL_DEPLOY_MULTI_PATH, &config) == 0,
                     "Guardian deployment YAML must parse");
    const auto* web = FindService(config, "web");
    const auto* gateway = FindService(config, "gateway");
    const auto* scheduler = FindService(config, "scheduler");
    ok = Expect(gateway != nullptr, "Guardian deployment must contain the Gateway service") && ok;
    ok = Expect(web != nullptr, "Guardian deployment must contain the Web service") && ok;
    ok = Expect(scheduler != nullptr, "Guardian deployment must contain the Scheduler service") && ok;
    if (!gateway || !web || !scheduler) return false;
    ok = Expect(FindPlugin(*gateway, kFlowLabelingPlugin) == nullptr, "Guardian Gateway must not load Flow Labeling") &&
         ok;
    ok = Expect(FindPlugin(*web, kFlowLabelingPlugin) == nullptr, "Guardian Web must not load Flow Labeling") && ok;
    const bool web_ok = ExpectWebEntryOptions(*web, "Guardian deployment");
    const bool providers_ok = ExpectSchedulerRuntime(*scheduler, "Guardian deployment", kCatalogOption);
    return web_ok && providers_ok && ok;
}

bool ExpectMatchingAsset(const std::filesystem::path& source, const std::filesystem::path& output,
                         const std::string& name) {
    bool ok = Expect(std::filesystem::is_regular_file(source), "source " + name + " must exist");
    ok = Expect(std::filesystem::is_regular_file(output), "flowsql build must stage output/config/" + name) && ok;
    if (!ok) return false;
    std::string expected = ReadFile(source);
    if (source.extension() == ".yaml") {
        const std::string original = "python3 -m flowsql.worker";
        const size_t position = expected.find(original);
        if (!Expect(position != std::string::npos, name + " must declare the Python Worker")) return false;
        expected.replace(position, original.size(), "./flowsql-worker");
    }
    return Expect(expected == ReadFile(output),
                  "staged " + name + " must preserve the source with the managed Worker command");
}

bool TestRuntimeAssets() {
    bool ok = ExpectMatchingAsset(FLOWSQL_DEPLOY_SINGLE_PATH, FLOWSQL_DEPLOY_SINGLE_OUTPUT_PATH, "deploy-single.yaml");
    ok = ExpectMatchingAsset(FLOWSQL_DEPLOY_MULTI_PATH, FLOWSQL_DEPLOY_MULTI_OUTPUT_PATH, "deploy-multi.yaml") && ok;
    ok = ExpectMatchingAsset(FLOWSQL_NPI_PROTOCOLS_SOURCE_PATH, FLOWSQL_NPI_PROTOCOLS_OUTPUT_PATH, "protocols.yml") &&
         ok;
    return ok;
}

bool TestNoDefaultDatabaseChannels() {
    const auto config_root = std::filesystem::path(FLOWSQL_DEPLOY_SINGLE_PATH).parent_path();
    bool ok = true;
    for (const auto& path : {config_root / "flowsql.yml", config_root / "docker/flowsql.yml"}) {
        const auto config = YAML::LoadFile(path.string());
        const auto channels = config["channels"]["database_channels"];
        ok = Expect(channels && channels.IsSequence() && channels.size() == 0,
                    path.string() + " must start without database channels") &&
             ok;
    }
    return ok;
}

bool TestStartScriptRuntimeLayout() {
    const std::filesystem::path repository_root =
        std::filesystem::path(FLOWSQL_DEPLOY_SINGLE_PATH).parent_path().parent_path();
    const std::filesystem::path start_script = repository_root / "start.sh";
    const std::filesystem::path runtime_root = repository_root / "build/output";
    const std::string script = ReadFile(start_script);

    bool ok = Expect(!script.empty(), "start.sh must be readable");
    ok = Expect(script.find("cd \"$(dirname \"$0\")/build/output\"") != std::string::npos,
                "start.sh must enter build/output before starting FlowSQL") &&
         ok;
    ok = Expect(script.find("LD_LIBRARY_PATH") != std::string::npos,
                "start.sh must expose build/output through LD_LIBRARY_PATH") &&
         ok;
    ok = Expect(script.find("exec ./flowsql --config config/deploy-single.yaml") != std::string::npos,
                "start.sh must use the staged single-process config") &&
         ok;
    ok = Expect(std::filesystem::is_regular_file(runtime_root / "flowsql"),
                "start.sh runtime must contain the FlowSQL executable") &&
         ok;
    ok = Expect(std::filesystem::is_regular_file(runtime_root / "config/deploy-single.yaml"),
                "start.sh runtime must contain the staged single-process config") &&
         ok;
    ok = Expect(std::filesystem::is_regular_file(runtime_root / "config/protocols.yml"),
                "start.sh runtime must contain the staged NPI protocol definition") &&
         ok;
    ok = Expect(std::filesystem::is_regular_file(runtime_root / "flowsql-worker"),
                "runtime must contain the managed Python Worker launcher") &&
         ok;
    ok = Expect(std::filesystem::is_regular_file(runtime_root / "python/flowsql/worker.py"),
                "runtime must contain the Python Worker package") &&
         ok;
    ok = Expect(std::filesystem::is_regular_file(runtime_root / kNpmBasicPlugin),
                "start.sh runtime must contain the npm.basic provider") &&
         ok;
    ok = Expect(std::filesystem::is_regular_file(runtime_root / kConfigChannelPlugin),
                "start.sh runtime must contain the Config Channel provider") &&
         ok;
    ok = Expect(std::filesystem::is_regular_file(runtime_root / kKafkaPlugin),
                "start.sh runtime must contain the Kafka provider") &&
         ok;
#if FLOWSQL_FLOW_LABELING_BUILT
    ok = Expect(std::filesystem::is_regular_file(runtime_root / kFlowLabelingPlugin),
                "ON/AUTO-enabled runtime must contain the Flow Labeling provider") &&
         ok;
#endif
    return ok;
}

bool TestStartScriptFrontendBuildOption() {
    const std::filesystem::path repository_root =
        std::filesystem::path(FLOWSQL_DEPLOY_SINGLE_PATH).parent_path().parent_path();
    const std::string script = ReadFile(repository_root / "start.sh");

    bool ok = Expect(script.find("--build-frontend") != std::string::npos,
                     "start.sh must expose the optional frontend build flag");
    ok = Expect(script.find("npm run build --prefix") != std::string::npos,
                "frontend build flag must run the production frontend build") &&
         ok;
    ok = Expect(script.find("src/frontend") != std::string::npos,
                "frontend build must target the repository frontend project") &&
         ok;
    ok = Expect(script.find("cmake -E remove_directory") != std::string::npos,
                "frontend deployment must remove stale static assets") &&
         ok;
    ok = Expect(script.find("cmake -E copy_directory") != std::string::npos,
                "frontend deployment must copy the complete dist directory") &&
         ok;
    ok = Expect(script.find("src/frontend/dist") != std::string::npos,
                "frontend deployment must use the production dist directory") &&
         ok;
    ok = Expect(script.find("build/output/static") != std::string::npos,
                "frontend deployment must target the Web runtime static directory") &&
         ok;
    ok = Expect(script.find("build/output/static/index.html") != std::string::npos,
                "frontend deployment must verify the deployed entry point") &&
         ok;
    ok = Expect(script.find("Unknown option") != std::string::npos,
                "start.sh must reject unknown options before starting the service") &&
         ok;
    return ok;
}

bool TestPcapFilePersistenceDocumentation() {
    const std::filesystem::path repository_root =
        std::filesystem::path(FLOWSQL_DEPLOY_SINGLE_PATH).parent_path().parent_path();
    const std::string readme = ReadFile(repository_root / "README.md");
    const std::string npm_guide = ReadFile(repository_root / "docs" / "npm.md");

    bool ok = Expect(readme.find("(docs/npm.md#pcap-文件通道持久化与备份)") != std::string::npos,
                     "README must link to pcapfile persistence in the NPM guide");
    ok = Expect(npm_guide.find("### PCAP 文件通道持久化与备份") != std::string::npos,
                "NPM guide must document pcapfile persistence") &&
         ok;
    ok = Expect(npm_guide.find(kPcapFileOption) != std::string::npos,
                "NPM guide must document the native pcapfile database path") &&
         ok;
    ok = Expect(npm_guide.find("build/output/uploads/pcapfile/") != std::string::npos,
                "NPM guide must document the native managed capture path") &&
         ok;
    ok = Expect(npm_guide.find("同一运行数据单元") != std::string::npos,
                "NPM guide must couple native pcapfile database and managed capture lifecycle") &&
         ok;
    ok = Expect(npm_guide.find("/opt/flowsql/uploads/.meta/pcapfile.db") != std::string::npos,
                "NPM guide must document the Docker pcapfile database path") &&
         ok;
    ok = Expect(npm_guide.find("SQL 任务执行完成") != std::string::npos,
                "NPM guide must explain that completed SQL does not remove the base channel") &&
         ok;
    ok = Expect(npm_guide.find("显式删除通道") != std::string::npos,
                "NPM guide must distinguish explicit channel deletion") &&
         ok;
    ok = Expect(npm_guide.find("pcap-uploads") != std::string::npos,
                "NPM guide must identify the Docker persistence volume") &&
         ok;
    return ok;
}

}  // namespace

int main() {
    bool ok = TestPluginObjectContract();
    ok = TestSingleProcessConfig() && ok;
    ok = TestGuardianConfig() && ok;
    ok = TestRuntimeAssets() && ok;
    ok = TestNoDefaultDatabaseChannels() && ok;
    ok = TestStartScriptRuntimeLayout() && ok;
    ok = TestStartScriptFrontendBuildOption() && ok;
    ok = TestPcapFilePersistenceDocumentation() && ok;
    if (!ok) return 1;
    std::cout << "Native deployment contract tests passed\n";
    return 0;
}
