// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "kafka_reader.h"
#include <framework/interfaces/ijob_recovery.h>
#include <framework/interfaces/ipacket_family.h>
#include <cerrno>
#include <cstring>
#include <map>
#include "kafka_packet_reader.h"
#include "kafka_plugin.h"

namespace flowsql::channels::kafka {
StructuredReader::StructuredReader(std::string name, StructuredConfig config,
                                   std::shared_ptr<IKafkaClientSession> session)
    : name_(std::move(name)), config_(std::move(config)), session_(std::move(session)) {
    arrow_schema_ = StructuredSchema(config_);
    schema_ = arrow_schema_->ToString(true);
}
int StructuredReader::Open() {
    if (opened_) return EALREADY;
    if (cancelled_ || !session_) return ECANCELED;
    void* capability = nullptr;
    int rc = session_->QueryInterface(IID_KAFKA_CONSUMER_SESSION, &capability);
    if (rc || !capability) return rc ? rc : ENOTSUP;
    consumer_ = static_cast<IKafkaConsumerSession*>(capability);
    rc = consumer_->StartConsumer(config_.offset_reset.c_str(), config_.max_message_bytes);
    if (!rc) opened_ = true;
    return rc;
}
int StructuredReader::AcquireWindows(const IResultSinkWriter& writer, WindowBinding* binding) {
    auto* client = dynamic_cast<Client*>(session_.get());
    if (!client || !opened_ || outstanding_) return ENOTSUP;
    KafkaWindowTarget target;
    auto* sink = dynamic_cast<const IKafkaWindowSink*>(&writer);
    if (sink && sink->WindowTarget(&target)) return ENOTSUP;
    if (binding->checkpoint) {
        binding->source_cluster = client->ClusterId();
        binding->target_cluster = target.cluster_id;
        if (binding->source_cluster.empty() || target.cluster_id.empty() || config_.commit_policy != "after_success")
            return ESTALE;
    }
    int rc = client->AcquireWindows(target, &binding->partitions, binding->checkpoint ? &binding->starts : nullptr,
                                    config_.offset_reset);
    if (!rc) rc = client->CheckDedicatedGroup(&binding->ownership);
    if (rc) return rc;
    const auto& snapshot = session_->Snapshot();
    binding->commit_policy = config_.commit_policy;
    binding->offset_reset = config_.offset_reset;
    binding->channel_revision = snapshot.channel_revision;
    binding->connection_revision = snapshot.connection_revision;
    checkpoint_offsets_ = binding->starts;
    window_owner_ = binding->ownership;
    return 0;
}
int StructuredReader::Resume(const std::vector<KafkaOffset>& positions) {
    if (config_.offset_reset != "error" || config_.commit_policy != "after_success") return EINVAL;
    auto* client = dynamic_cast<Client*>(session_.get());
    return client ? client->Resume(positions) : ENOTSUP;
}
int StructuredReader::CheckAssignment(const std::string& ownership) {
    if (window_owner_.empty()) return EINVAL;
    if (ownership != window_owner_) return ESTALE;
    return static_cast<Client*>(session_.get())->CheckAssignment();
}
int StructuredReader::DescribeWindowBatch(WindowBatch* batch) {
    if (!batch->rows || batch->rows != outstanding_ || window_owner_.empty()) return EINVAL;
    batch->partitions = std::static_pointer_cast<arrow::Int32Array>(outstanding_->GetColumnByName("__kafka_partition"));
    for (const auto& entry : offsets_) batch->next_offsets[entry.partition] = entry.next_offset;
    return 0;
}
int StructuredReader::Close() {
    Cancel();
    outstanding_.reset();
    consumer_ = nullptr;
    opened_ = false;
    session_.reset();
    return 0;
}
void StructuredReader::Cancel() {
    cancelled_ = true;
    if (session_) session_->Cancel();
}
BlockPollEvent StructuredReader::Error(int error) {
    terminal_error_ = error;
    terminal_ = true;
    return {BlockPollEvent::kError, nullptr, error};
}
BlockPollEvent StructuredReader::PollBlock(int timeout_ms) {
    if (cancelled_) return {BlockPollEvent::kCancelled, nullptr, ECANCELED};
    if (terminal_) return {BlockPollEvent::kError, nullptr, terminal_error_};
    if (!opened_ || timeout_ms < 0 || timeout_ms > 30000) return Error(EINVAL);
    if (outstanding_) return {BlockPollEvent::kError, nullptr, EBUSY};
    std::vector<KafkaMessage> messages;
    auto next = checkpoint_offsets_;
    size_t bytes = 0;
    do {
        KafkaMessage message;
        int rc = consumer_->PollMessage(messages.empty() ? timeout_ms : 0, &message);
        if (rc == EAGAIN) break;
        if (rc == ECANCELED) return {BlockPollEvent::kCancelled, nullptr, rc};
        if (rc) return Error(rc);
        if (message.offset < 0 || message.offset == INT64_MAX || message.partition < 0) return Error(EPROTO);
        if (!checkpoint_offsets_.empty() &&
            (!next.count(message.partition) || message.offset < next.at(message.partition)))
            return Error(ESTALE);
        next[message.partition] = std::max(next[message.partition], message.offset + 1);
        bytes += message.value.size() + message.key.size();
        messages.push_back(std::move(message));
    } while (messages.size() < config_.max_batch_rows && bytes < 16777216);
    if (messages.empty()) return {BlockPollEvent::kTimeout, nullptr, 0};
    auto decoded = DecodeStructured(config_, messages);
    if (!decoded.ok()) return Error(EILSEQ);
    outstanding_ = *decoded;
    offsets_.clear();
    for (const auto& [partition, offset] : next) offsets_.push_back({partition, offset});
    acknowledged_ = false;
    return {BlockPollEvent::kData, outstanding_, 0};
}
int StructuredReader::AcknowledgeBlock(const std::shared_ptr<arrow::RecordBatch>& block) {
    if (cancelled_) return ECANCELED;
    if (!block || block != outstanding_ || acknowledged_) return EINVAL;
    int rc = config_.commit_policy == "none" ? 0 : consumer_->CommitOffsets(offsets_, 3000);
    if (!rc && !checkpoint_offsets_.empty()) {
        rc = dynamic_cast<Client&>(*session_).VerifyCommitted(offsets_);
        if (!rc) rc = CheckAssignment(window_owner_);
        if (!rc)
            for (const auto& p : offsets_) checkpoint_offsets_[p.partition] = p.next_offset;
    }
    if (rc) {
        Error(rc);
        return rc;
    }
    acknowledged_ = true;
    return 0;
}
int StructuredReader::ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>& block) {
    if (!block || block != outstanding_) return EINVAL;
    if (!acknowledged_) Error(ECANCELED);
    outstanding_.reset();
    offsets_.clear();
    return 0;
}
namespace {
class Definition final : public IBlockStreamChannel, public IBlockStreamSchema, public IWindowSourceDefinition {
 public:
    Definition(std::string name, std::shared_ptr<arrow::Schema> schema, bool structured)
        : name_(std::move(name)),
          schema_(schema->ToString(true)),
          arrow_schema_(std::move(schema)),
          structured_(structured) {}
    bool SupportsPartitionedWindows() const override { return structured_; }
    const char* Category() override { return "kafka"; }
    const char* Name() override { return name_.c_str(); }
    const char* Type() override { return ChannelType::kBlockStream; }
    const char* Schema() override { return schema_.c_str(); }
    std::shared_ptr<arrow::Schema> ArrowSchema() const override { return arrow_schema_; }
    int Open() override { return ENOTSUP; }
    int Close() override { return 0; }
    int Flush() override { return 0; }
    bool IsOpened() const override { return false; }
    BlockPollEvent PollBlock(int) override { return {BlockPollEvent::kError, nullptr, ENOTSUP}; }
    int ReleaseBlock(const std::shared_ptr<arrow::RecordBatch>&) override { return EINVAL; }
    void Cancel() override {}
    bool IsFinished() const override { return false; }

 private:
    std::string name_, schema_;
    std::shared_ptr<arrow::Schema> arrow_schema_;
    bool structured_;
};
}  // namespace
IBlockStreamChannel* Plugin::Get(const char* type, const char* name) {
    if (!type || std::strcmp(type, "kafka") || !name) return nullptr;
    try {
        auto rows = store_.Query("channels", name);
        if (rows["items"].Empty()) return nullptr;
        auto& row = rows["items"][0];
        if (Text(row, "role") == "sink" || !row.HasMember("payload_options") ||
            !row["payload_options"].HasMember("source") || row["payload_options"]["source"].ObjectEmpty())
            return nullptr;
        const auto kind = Text(row, "payload_kind");
        const auto schema = kind == "packet"
                                ? packet::PacketFamilySchema()
                                : StructuredSchema(ParseStructuredConfig(row["payload_options"]["source"]));
        const auto key = std::string(name) + ":" + std::to_string(row["revision"].GetUint64());
        std::lock_guard<std::mutex> lock(readers_mutex_);
        auto& definition = definitions_[key];
        if (!definition) definition = std::make_unique<Definition>(name, schema, kind == "structured");
        return definition.get();
    } catch (...) {
        return nullptr;
    }
}
void Plugin::List(std::function<void(const char*, const char*, IBlockStreamChannel*)> callback) {
    std::string after;
    while (true) {
        auto rows = store_.Query("channels", "", after, 100);
        for (const auto& row : rows["items"].GetArray()) {
            auto name = Text(row, "name");
            if (auto* channel = Get("kafka", name.c_str())) callback("kafka", name.c_str(), channel);
            after = name;
        }
        if (rows["items"].Size() < 100) break;
    }
}
void Plugin::DescribeChannelTypes(std::function<void(const BlockStreamChannelTypeDescriptor&)> callback) const {
    BlockStreamChannelTypeDescriptor descriptor;
    descriptor.channel_type = "kafka";
    descriptor.display_name = "Kafka 结构化 JSON / 原始包";
    descriptor.allowed_roles = {"source"};
    callback(descriptor);
}
int Plugin::Resolve(const FilterDomainResolveRequest& request, FilterDomainResolveResult* result) const {
    if (!request.target_category || std::string(request.target_category) != "kafka" || !request.output_schema ||
        !request.output_schema->Equals(*packet::PacketFamilySchema(), true))
        return ENOTSUP;
    auto next = request;
    next.target_category = "pcapfile";
    return pcapfile::PcapFilterDomainResolver().Resolve(next, result);
}
int Plugin::CreateReader(const BlockStreamReaderConfig& config, IBlockStreamChannel** output) {
    if (!output) return EINVAL;
    *output = nullptr;
    if (!config.source_category || std::strcmp(config.source_category, "kafka")) return ENOTSUP;
    if (config.contract_version != 1 || !config.source_name || !config.task_id || !*config.task_id ||
        !config.pushed_filter_plan_json)
        return EINVAL;
    try {
        auto plan = Parse(config.pushed_filter_plan_json);
        if (!plan.HasMember("root") || !plan["root"].IsNull()) return ENOTSUP;
    } catch (...) {
        return EINVAL;
    }
    {
        std::lock_guard<std::mutex> lock(readers_mutex_);
        if (!reader_names_.insert(config.source_name).second) return EBUSY;
    }
    IKafkaClientSession* raw = nullptr;
    std::string error;
    int rc = OpenSession(config.source_name, "source", &raw, &error);
    std::shared_ptr<IKafkaClientSession> session(raw, [this](IKafkaClientSession* value) {
        if (value) ReleaseSession(value);
    });
    try {
        if (!rc) {
            const auto& options = static_cast<Client*>(raw)->SourceOptions();
            if (options.empty())
                rc = ENOTSUP;
            else {
                std::unique_ptr<IBlockStreamChannel> reader;
                if (raw->Snapshot().payload_kind == "packet") {
                    auto* protocol = querier_ ? static_cast<IProtocol*>(querier_->First(IID_PROTOCOL)) : nullptr;
                    if (!protocol)
                        rc = ENODEV;
                    else
                        reader = std::make_unique<PacketReader>(
                            config.source_name, ParsePacketSourceConfig(Parse(options)), session, protocol);
                } else {
                    auto source = ParseStructuredConfig(Parse(options));
                    if (auto* jobs =
                            querier_ ? static_cast<IJobRecovery*>(querier_->First(IID_JOB_RECOVERY)) : nullptr) {
                        JobExecution run;
                        if (!jobs->GetExecution(config.task_id, &run) && run.trigger != "manual")
                            source.offset_reset = "error";
                    }
                    reader = std::make_unique<StructuredReader>(config.source_name, source, session);
                }
                if (!rc) rc = reader->Open();
                if (!rc) {
                    std::lock_guard<std::mutex> lock(readers_mutex_);
                    *output = reader.get();
                    readers_[reader.get()] = std::move(reader);
                    return 0;
                }
            }
        }
    } catch (...) {
        rc = EINVAL;
    }
    std::lock_guard<std::mutex> lock(readers_mutex_);
    reader_names_.erase(config.source_name);
    return rc;
}
void Plugin::ReleaseReader(IBlockStreamChannel* reader) {
    std::unique_ptr<IBlockStreamChannel> owner;
    {
        std::lock_guard<std::mutex> lock(readers_mutex_);
        auto i = readers_.find(reader);
        if (i == readers_.end()) return;
        reader_names_.erase(reader->Name());
        owner = std::move(i->second);
        readers_.erase(i);
    }
}
}  // namespace flowsql::channels::kafka
