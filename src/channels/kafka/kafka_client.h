// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/ikafka_recovery.h>
#include "kafka_window.h"

#include <framework/interfaces/ikafka_consumer_session.h>
#include <framework/interfaces/ikafka_producer_session.h>
#include <librdkafka/rdkafka.h>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <optional>
#include <thread>
#include <vector>
#include "kafka_store.h"

namespace flowsql::channels::kafka {
struct Deployment {
    std::map<std::string, std::string> files, environments;
    std::filesystem::path runtime_directory;
};
// A revoke or a second assignment permanently invalidates this run, even for identical partitions.
struct WindowAssignment {
    std::vector<int32_t> expected;
    bool assigned = false;
    int error = 0;
    int Assign(std::vector<int32_t> partitions);
    int Check(const std::vector<int32_t>& partitions, bool lost);
};
class Client final : public IKafkaClientSession,
                     public IKafkaConsumerSession,
                     public IKafkaProducerSession,
                     public IKafkaRecoverySession {
 public:
    Client(Binding binding, const Deployment& deployment);
    ~Client() override;
    const KafkaBindingSnapshot& Snapshot() const override { return binding_.snapshot; }
    int Probe(uint32_t timeout_ms, std::string* result) override;
    void Cancel() override;
    int QueryInterface(const Guid&, void** capability) override;
    static Json Capabilities();
    const std::string& SourceOptions() const { return binding_.source_options_json; }
    const std::string& SinkOptions() const { return binding_.sink_options_json; }
    int Produce(const std::vector<KafkaProduceMessage>&, uint32_t, KafkaDelivery*) override;
    int Drain(uint32_t) override;
    std::string ClusterId() const override;
    int AcquireWindows(const KafkaWindowTarget& target, std::vector<int32_t>* partitions,
                       std::map<int32_t, int64_t>* starts = nullptr, const std::string& reset = "error");
    int CheckAssignment();
    int CheckDedicatedGroup(std::string* owner);
    int VerifyCommitted(const std::vector<KafkaOffset>& positions) override;
    int Resume(const std::vector<KafkaOffset>& positions);
    int StartConsumer(const char* reset, uint32_t max_message_bytes) override;
    int PollMessage(uint32_t timeout_ms, KafkaMessage* message) override;
    int CommitOffsets(const std::vector<KafkaOffset>& offsets, uint32_t timeout_ms) override;

 private:
    int ReadStarts(const std::vector<int32_t>& ids, const std::string& reset, std::map<int32_t, int64_t>* starts);
    int OpenConsumer(const char* reset, uint32_t max_message_bytes, bool subscribe);
    std::map<int32_t, int64_t> resume_offsets_;
    std::string checkpoint_reset_;
    Binding binding_;
    Deployment deployment_;
    rd_kafka_t* client_ = nullptr;
    rd_kafka_t* consumer_ = nullptr;
    std::unique_ptr<rd_kafka_conf_t, decltype(&rd_kafka_conf_destroy)> consumer_config_{nullptr, rd_kafka_conf_destroy};
    uint32_t message_limit_ = 0;
    std::optional<WindowAssignment> windows_;
    std::optional<KafkaMessage> first_message_;
    static void StructuredRebalance(rd_kafka_t*, rd_kafka_resp_err_t, rd_kafka_topic_partition_list_t*, void*);
    int ReadPartitions(uint32_t timeout_ms, std::vector<int32_t>* partitions);
    bool packet_assigned_once_ = false;
    std::atomic<int> packet_ownership_error_{0};
    std::chrono::steady_clock::time_point packet_metadata_at_{};
    int CheckPacketTopology(uint32_t timeout_ms);
    int CheckPacketTopicPolicy(uint32_t timeout_ms);
    static void PacketRebalance(rd_kafka_t*, rd_kafka_resp_err_t, rd_kafka_topic_partition_list_t*, void*);
    std::filesystem::path temporary_;
    std::atomic<bool> cancelled_{false};
    std::atomic<int> callback_error_{0}, consumer_error_{0};
    std::mutex wait_mutex_, operation_mutex_;
    std::condition_variable wake_;
    std::string ccache_;
    std::atomic<bool> oauth_failed_{false};
    int64_t ticket_expires_ = 0;
    std::thread maintenance_;
    std::atomic<bool> ticket_ready_{false};
    std::atomic<int64_t> probe_deadline_ms_{0};
    std::string File(const std::string& reference, size_t limit);
    std::string Secret(const std::string& reference);
    void Configure(rd_kafka_conf_t* configuration);
    void ConfigureProducer(rd_kafka_conf_t* configuration);
    bool producer_failed_ = false;
    bool Ticket(std::chrono::steady_clock::time_point deadline);
    static void OAuth(rd_kafka_t*, const char*, void* opaque);
    static void Error(rd_kafka_t*, int error, const char*, void* opaque);
    static void ConsumerError(rd_kafka_t*, int error, const char*, void* opaque);
    static void Log(const rd_kafka_t*, int, const char*, const char*) {}
};
}  // namespace flowsql::channels::kafka
