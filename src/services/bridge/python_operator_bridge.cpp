// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "python_operator_bridge.h"

#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <common/channel_dataset.hpp>
#include <common/task_result_contract.hpp>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <sys/statvfs.h>

#include "arrow_ipc_serializer.h"
#include "framework/core/dataframe.h"
#include "framework/interfaces/idataframe_channel.h"
#include "shared_memory_guard.h"

namespace {

class HttpCancellation {
 public:
    HttpCancellation(httplib::Client* client, const std::function<bool()>& probe) {
        if (probe) {
            thread_ = std::thread([this, client, probe] {
                std::unique_lock<std::mutex> lock(mutex_);
                while (!finished_) {
                    lock.unlock();
                    if (probe()) client->stop();
                    lock.lock();
                    changed_.wait_for(lock, std::chrono::milliseconds(50), [this] { return finished_; });
                }
            });
        }
    }
    ~HttpCancellation() {
        if (thread_.joinable()) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                finished_ = true;
            }
            changed_.notify_one();
            thread_.join();
        }
    }

 private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool finished_ = false;
    std::thread thread_;
};

// 生成 UUID（Linux 标准方式）
std::string GenerateUUID() {
    std::ifstream ifs("/proc/sys/kernel/random/uuid");
    std::string uuid;
    if (ifs.is_open()) {
        std::getline(ifs, uuid);
    }
    return uuid;
}

// 选择共享内存目录：/dev/shm 可用且空间足够则优先，否则回退 /tmp
std::string ChooseShmDir() {
    struct statvfs stat;
    if (statvfs("/dev/shm", &stat) == 0) {
        // /dev/shm 可用且剩余空间 > 256MB
        uint64_t free_bytes = static_cast<uint64_t>(stat.f_bavail) * stat.f_frsize;
        if (free_bytes > 256ULL * 1024 * 1024) {
            return "/dev/shm";
        }
    }
    return "/tmp";
}

}  // namespace

namespace flowsql {
namespace bridge {

PythonOperatorBridge::PythonOperatorBridge(const OperatorMeta& meta, const std::string& host, int port)
    : meta_(meta), host_(host), port_(port) {
    client_ = std::make_unique<httplib::Client>(host, port);
    client_->set_connection_timeout(5);
    client_->set_read_timeout(30);
    client_->set_write_timeout(10);
    client_->set_keep_alive(true);
}

int PythonOperatorBridge::Work(IChannel* in, IChannel* out) {
    // 逻辑链：
    // 1) 校验输入输出通道类型并读取输入 DataFrame；
    // 2) 将输入序列化为 Arrow IPC 文件并发起 Python Worker 调用；
    // 3) 解析响应并反序列化输出批次；
    // 4) 写回输出通道并在任一失败点记录 last_error_。
    last_error_.clear();
    analysis_ = AnalysisOutput{};

    // 1. dynamic_cast 到 IDataFrameChannel
    auto* df_in = dynamic_cast<IDataFrameChannel*>(in);
    auto* df_out = dynamic_cast<IDataFrameChannel*>(out);
    if (!df_in || !df_out) {
        last_error_ = "channel type mismatch (expected IDataFrameChannel)";
        printf("PythonOperatorBridge[%s.%s]: %s\n", meta_.category.c_str(), meta_.name.c_str(), last_error_.c_str());
        return -1;
    }

    // 2. 从输入通道读取 DataFrame
    DataFrame in_frame;
    if (df_in->Read(&in_frame) != 0) {
        last_error_ = "Read from input channel failed";
        printf("PythonOperatorBridge[%s.%s]: %s\n", meta_.category.c_str(), meta_.name.c_str(), last_error_.c_str());
        return -1;
    }

    // 3. 序列化 Arrow IPC 到共享内存文件
    auto batch = in_frame.ToArrow();
    if (!batch) {
        last_error_ = "ToArrow() returned null";
        printf("PythonOperatorBridge[%s.%s]: %s\n", meta_.category.c_str(), meta_.name.c_str(), last_error_.c_str());
        return -1;
    }

    std::string shm_dir = ChooseShmDir();
    std::string uuid = GenerateUUID();
    if (uuid.empty()) {
        last_error_ = "Failed to generate UUID";
        printf("PythonOperatorBridge[%s.%s]: %s\n", meta_.category.c_str(), meta_.name.c_str(), last_error_.c_str());
        return -1;
    }

    std::string in_path = shm_dir + "/flowsql_" + uuid + "_in";
    std::string out_path = shm_dir + "/flowsql_" + uuid + "_out";
    SharedMemoryGuard guard(in_path, out_path);

    if (ArrowIpcSerializer::SerializeToFile(batch, in_path) != 0) {
        last_error_ = "Arrow IPC serialize to file failed";
        printf("PythonOperatorBridge[%s.%s]: %s\n", meta_.category.c_str(), meta_.name.c_str(), last_error_.c_str());
        return -1;
    }

    if (invocation_token_.empty()) {
        dataset::Json request(rapidjson::kObjectType);
        auto& a = request.GetAllocator();
        rapidjson::Value parameters(rapidjson::kObjectType);
        for (const auto& [key, value] : parameters_) dataset::Set(parameters, key.c_str(), value, a);
        request.AddMember("parameters", parameters, a)
            .AddMember("inputs", rapidjson::Value(rapidjson::kArrayType), a)
            .AddMember("execution_context", rapidjson::Value(rapidjson::kObjectType), a);
        std::string resolved;
        DataSemanticsError error;
        if (ResolveInvocation(dataset::Encode(request).c_str(), &resolved, &error)) {
            last_error_ = error.code + ": " + error.message;
            return -1;
        }
    }
    // 4. HTTP POST JSON 路径到 Python Worker
    std::string path = "/operators/python/work/" + meta_.category + "/" + meta_.name;

    rapidjson::StringBuffer sb;
    rapidjson::Writer<rapidjson::StringBuffer> json_writer(sb);
    json_writer.StartObject();
    json_writer.Key("input");
    json_writer.String(in_path.c_str());
    json_writer.Key("component_revision");
    json_writer.String(meta_.contract.component_revision.c_str());
    json_writer.Key("invocation_token");
    json_writer.String(invocation_token_.c_str());
    json_writer.EndObject();

    auto res = [&] {
        HttpCancellation cancellation(client_.get(), cancellation_probe_);
        return client_->Post(path, sb.GetString(), "application/json");
    }();
    // Work consumes the token. A transport error leaves cleanup to ReleaseInvocation.
    if (res) invocation_token_.clear();

    if (!res) {
        last_error_ = cancellation_probe_ && cancellation_probe_()
                          ? "Python invocation cancelled"
                          : "HTTP POST to Python Worker failed (connection error)";
        printf("PythonOperatorBridge[%s.%s]: %s\n", meta_.category.c_str(), meta_.name.c_str(), last_error_.c_str());
        return -1;
    }

    if (res->status != 200) {
        last_error_ = "Python Worker returned HTTP " + std::to_string(res->status);
        if (!res->body.empty()) {
            rapidjson::Document doc;
            doc.Parse(res->body.c_str());
            if (!doc.HasParseError() && doc.IsObject() && doc.HasMember("detail") && doc["detail"].IsString()) {
                last_error_ += ": " + std::string(doc["detail"].GetString());
            } else {
                last_error_ += ": " + res->body;
            }
        }
        printf("PythonOperatorBridge[%s.%s]: %s\n", meta_.category.c_str(), meta_.name.c_str(), last_error_.c_str());
        return -1;
    }

    DataFrame out_frame;
    try {
        auto response = task_results::Parse(res->body);
        task_results::Keys(response, {"datasets", "basis", "views"});
        task_results::Require(response.HasMember("datasets") && response["datasets"].IsArray() &&
                                  !response["datasets"].Empty() && response["datasets"].Size() <= 33 &&
                                  response.HasMember("basis") && response.HasMember("views"),
                              "invalid Worker result manifest");
        TaskResultPublish publication;
        publication.execution_id = "worker";
        publication.producer = meta_.category + "." + meta_.name;
        publication.analysis.basis_json = dataset::Encode(response["basis"]);
        publication.analysis.views_json = dataset::Encode(response["views"]);
        uint64_t file_bytes = 0;
        for (size_t index = 0; index < response["datasets"].Size(); ++index) {
            const auto& entry = response["datasets"][index];
            task_results::Keys(entry, {"dataset_id", "path"});
            const auto expected = out_path + (index ? "_" + std::to_string(index - 1) : "");
            task_results::Require(dataset::Get(entry, "path") == expected, "unexpected Worker IPC path");
            auto input = arrow::io::ReadableFile::Open(expected);
            task_results::Require(input.ok(), "cannot open Worker IPC dataset");
            auto size = (*input)->GetSize();
            task_results::Require(size.ok() && *size >= 0, "cannot size Worker IPC dataset");
            file_bytes += *size;
            task_results::Require(file_bytes <= 67108864, "Worker IPC result exceeds 64 MiB");
            auto reader = arrow::ipc::RecordBatchStreamReader::Open(*input);
            task_results::Require(reader.ok(), "invalid Worker Arrow stream");
            auto table = (*reader)->ToTable();
            task_results::Require(table.ok(), "cannot read Worker Arrow table");
            if (!index) {
                task_results::Require(dataset::Get(entry, "dataset_id") == "primary", "primary dataset required");
                publication.primary = *table;
            } else {
                publication.analysis.auxiliary.push_back({dataset::Get(entry, "dataset_id"), *table});
            }
        }
        task_results::Validate(publication, 67108864);
        auto batch_result = publication.primary->CombineChunksToBatch();
        task_results::Require(batch_result.ok(), "cannot combine Worker primary table");
        out_frame.FromArrow(*batch_result);
        analysis_ = std::move(publication.analysis);
    } catch (const std::invalid_argument& error) {
        last_error_ = error.what();
        return -1;
    }

    if (df_out->Write(&out_frame) != 0) {
        last_error_ = "Write to output channel failed";
        printf("PythonOperatorBridge[%s.%s]: %s\n", meta_.category.c_str(), meta_.name.c_str(), last_error_.c_str());
        return -1;
    }

    return 0;
}

void PythonOperatorBridge::ReleaseInvocation() {
    if (invocation_token_.empty()) return;
    dataset::Json request(rapidjson::kObjectType);
    dataset::Set(request, "invocation_token", invocation_token_, request.GetAllocator());
    (void)client_->Post("/operators/python/invocations/release", dataset::Encode(request), "application/json");
    invocation_token_.clear();
}
PythonOperatorBridge::~PythonOperatorBridge() { ReleaseInvocation(); }
int PythonOperatorBridge::Configure(const char* key, const char* value) {
    if (!key || !value) return -1;
    ReleaseInvocation();
    parameters_[key] = value;
    return 0;
}
int PythonOperatorBridge::ResolveInvocation(const char* text, std::string* out, DataSemanticsError* error) {
    using namespace dataset;
    if (out) out->clear();
    if (error) *error = {};
    if (!out) return Fail(error, "CONTRACT_INVALID", "adapter result required");
    Json request;
    const std::string input = text ? text : "";
    if (input.size() > 12 * 1024 * 1024 || !JsonNestingWithin(input, 64))
        return Fail(error, "LIMIT_EXCEEDED", "adapter request limit");
    request.Parse(input.c_str());
    if (!request.IsObject() || !request.HasMember("parameters") || !request["parameters"].IsObject() ||
        !request.HasMember("inputs") || !request["inputs"].IsArray() || !request.HasMember("execution_context") ||
        !request["execution_context"].IsObject())
        return Fail(error, "CONTRACT_INVALID", "invalid adapter request");
    // Configure and metadata must describe the same invocation, including escaped values.
    Json configured(rapidjson::kObjectType);
    for (const auto& [key, value] : parameters_) Set(configured, key.c_str(), value, configured.GetAllocator());
    if (request["parameters"] != configured)
        return Fail(error, "COMPONENT_CHANGED", "parameters differ from configured invocation");
    ReleaseInvocation();
    Set(request, "component_revision", meta_.contract.component_revision, request.GetAllocator());
    auto response = client_->Post("/operators/python/invocations/prepare/" + meta_.category + "/" + meta_.name,
                                  Encode(request), "application/json");
    if (!response) return Fail(error, "UNAVAILABLE", "Python invocation adapter unavailable");
    if (response->body.size() > 12 * 1024 * 1024 || !JsonNestingWithin(response->body, 64))
        return Fail(error, "LIMIT_EXCEEDED", "adapter response limit");
    Json result;
    result.Parse(response->body.c_str());
    if (response->status != 200) {
        const auto& issue = result.IsObject() && result.HasMember("error") ? result["error"] : result;
        return Fail(error, Get(issue, "code", "UNAVAILABLE"), Get(issue, "message", "Python adapter failed"));
    }
    if (!result.IsObject() || Get(result, "invocation_token").empty() ||
        Get(result, "component_revision") != meta_.contract.component_revision ||
        !result.HasMember("effective_parameters") || !result["effective_parameters"].IsObject() ||
        !result.HasMember("inputs") || !result["inputs"].IsArray() || !result.HasMember("config_refs") ||
        !result["config_refs"].IsArray())
        return Fail(error, "UNAVAILABLE", "invalid Python adapter response");
    invocation_token_ = Get(result, "invocation_token");
    result.RemoveMember("invocation_token");
    result.RemoveMember("component_revision");
    *out = Encode(result);
    return 0;
}

}  // namespace bridge
}  // namespace flowsql
