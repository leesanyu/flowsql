// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <channels/pcapfile/packet_filter_domain.h>
#include <common/iplugin.h>
#include <framework/interfaces/iblock_stream_channel_descriptor.h>
#include <framework/interfaces/iblock_stream_factory.h>
#include <framework/interfaces/iblock_stream_reader.h>
#include <framework/interfaces/ichannel_dataset_descriptor.h>
#include <framework/interfaces/ipacket_sink.h>
#include <framework/interfaces/irouter_handle.h>
#include <framework/interfaces/istream_window.h>
#include <memory>
#include <set>
#include "kafka_client.h"

namespace flowsql::channels::kafka {
class Plugin final : public IPlugin,
                     public IKafkaConnectionService,
                     public IRouterHandle,
                     public IKafkaChannelCatalog,
                     public IBlockStreamFactory,
                     public IBlockStreamReaderFactory,
                     public IBlockStreamChannelDescriptor,
                     public IWindowSinkFactory,
                     public IPacketSinkFactory,
                     public IFilterDomainResolver,
                     public IChannelDatasetDescriptor {
 public:
    int Option(const char* options) override;
    int Load(IQuerier*) override;
    int Start() override;
    int Stop() override;
    int Unload() override;
    int OpenSession(const char* name, const char* usage, IKafkaClientSession** session, std::string* error) override;
    void ReleaseSession(IKafkaClientSession* session) override;
    void EnumRoutes(std::function<void(const RouteItem&)> callback) override;
    ~Plugin() override { Unload(); }
    bool SupportsWindowTarget(const std::string& target) override;
    int CreateWriter(const ResultSinkContext&, std::unique_ptr<IResultSinkWriter>*) override;
    int CreateWriter(const PacketSinkContext&, std::unique_ptr<IPacketSinkWriter>*) override;
    int DescribeChannel(const char* name, KafkaChannelDescription* description) override;
    const char* ProviderId() const override { return "kafka"; }
    int Describe(const ChannelDatasetRequest&, ChannelDatasetSnapshot*, DataSemanticsError*) override;
    Store& Definitions() { return store_; }
    const Deployment& Environment() const { return deployment_; }
    IBlockStreamChannel* Get(const char* type, const char* name) override;
    void List(std::function<void(const char*, const char*, IBlockStreamChannel*)> callback) override;
    int CreateReader(const BlockStreamReaderConfig& config, IBlockStreamChannel** output) override;
    void ReleaseReader(IBlockStreamChannel* reader) override;
    void DescribeChannelTypes(std::function<void(const BlockStreamChannelTypeDescriptor&)> callback) const override;
    int Resolve(const FilterDomainResolveRequest&, FilterDomainResolveResult*) const override;

 private:
    struct Verification {
        std::mutex mutex;
        std::thread worker;
        std::shared_ptr<Client> client;
        bool done = false, cancelled = false, draft = false;
        Json result;
        KafkaBindingSnapshot snapshot;
        std::string target, name, files_stamp;
        std::chrono::steady_clock::time_point completed;
    };
    int32_t Handle(const std::string& operation, const std::string& request, std::string& response);
    Json DefinitionsJson();
    Json StartTest(const Json& request);
    Json Test(const Json& request, bool cancel);
    void StopTests();
    void CheckConnection(const rapidjson::Value& connection);
    void PruneTests();
    void AttachVerification(Json& result, const std::string& kind);
    std::string FilesStamp() const;
    std::mutex tests_mutex_;
    std::condition_variable tests_changed_;
    std::thread tests_cleanup_;
    std::map<std::string, std::shared_ptr<Verification>> tests_;
    uint64_t next_test_ = 0;
    bool tests_stopping_ = false;
    Json capabilities_;
    Json options_;
    int default_lock_ = -1;
    Store store_;
    Deployment deployment_;
    IQuerier* querier_ = nullptr;
    std::mutex sessions_mutex_;
    std::condition_variable sessions_drained_;
    std::set<Client*> sessions_;
    bool stopping_ = false;
    size_t pending_ = 0;
    std::mutex readers_mutex_;
    std::set<std::string> reader_names_, writer_names_;
    std::map<std::string, std::unique_ptr<IBlockStreamChannel>> definitions_;
    std::map<IBlockStreamChannel*, std::unique_ptr<IBlockStreamChannel>> readers_;
};
}  // namespace flowsql::channels::kafka
