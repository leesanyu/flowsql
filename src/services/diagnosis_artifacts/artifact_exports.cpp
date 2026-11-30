// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <openssl/evp.h>
#include "artifact_plugin.h"
#include "artifact_renderer.h"

namespace flowsql::artifacts {
using namespace dataset;
namespace {
std::string Decode(const Value& value) {
    if (!value.HasMember("data_base64") || !value["data_base64"].IsString())
        throw AccessError("RENDER_FAILED", "export renderer did not return binary content", 500);
    const auto encoded = Get(value, "data_base64");
    if (encoded.empty() || encoded.size() % 4)
        throw AccessError("RENDER_FAILED", "export renderer returned invalid base64", 500);
    std::string bytes(encoded.size() / 4 * 3, '\0');
    const int length = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(bytes.data()),
                                       reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size());
    if (length < 0) throw AccessError("RENDER_FAILED", "export renderer returned invalid base64", 500);
    bytes.resize(length - (encoded.back() == '=') - (encoded[encoded.size() - 2] == '='));
    return bytes;
}
}  // namespace
void ArtifactPlugin::StartExports() {
    stopping_ = false;
    export_cancel_ = false;
    export_worker_ = std::thread([this] { ExportLoop(); });
}
void ArtifactPlugin::StopExports() {
    {
        std::lock_guard<std::mutex> lock(export_mutex_);
        stopping_ = true;
        export_cancel_ = true;
    }
    export_ready_.notify_one();
    if (export_worker_.joinable()) export_worker_.join();
}
void ArtifactPlugin::ExportLoop() {
    while (true) {
        Json operation;
        {
            std::unique_lock<std::mutex> lock(export_mutex_);
            if (stopping_) return;
            operation = store_->ClaimExport();
            if (operation.IsNull()) {
                export_ready_.wait_for(lock, std::chrono::milliseconds(250));
                continue;
            }
            exporting_ = Get(operation, "operation_id");
            export_cancel_ = false;
        }
        const auto id = Get(operation, "operation_id"), owner = Get(operation, "owner");
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        try {
            auto input = store_->ExportContent(owner, operation);
            Set(input, "chromium_executable", chromium_executable_, input.GetAllocator());
            Set(input, "render_profile", state_path_ + ".render-profile", input.GetAllocator());
            std::unique_lock<std::mutex> rendering(render_mutex_, std::defer_lock);
            while (!rendering.try_lock()) {
                if (export_cancel_) throw AccessError("EXPORT_CANCELLED", "export cancelled", 409);
                if (std::chrono::steady_clock::now() >= end)
                    throw AccessError("RENDER_TIMEOUT", "renderer remained busy beyond export budget", 408);
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
            if (remaining <= 0) throw AccessError("RENDER_TIMEOUT", "export exceeded budget", 408);
            auto rendered = RunArtifactRenderer(web_root_ + "/export.mjs", input,
                                                {uint64_t(remaining), 50331648, 384, &export_cancel_});
            store_->CompleteExport(owner, id, Decode(rendered), grants_.at(owner).quota);
        } catch (const AccessError& error) {
            std::lock_guard<std::mutex> lock(export_mutex_);
            store_->FailExport(owner, id, stopping_ ? "EXPORT_INTERRUPTED" : error.code);
        }
        {
            std::lock_guard<std::mutex> lock(export_mutex_);
            exporting_.clear();
        }
    }
}
}  // namespace flowsql::artifacts
