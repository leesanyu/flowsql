// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <common/iplugin.h>
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <set>
#include <thread>
#include "artifact_store.h"

namespace flowsql::artifacts {
struct Grant {
    std::set<std::string> permissions;
    Quota quota;
};
class __attribute__((visibility("default"))) ArtifactPlugin : public IPlugin,
                                                              public IAccessToolModule,
                                                              public IAccessWebModule {
 public:
    ~ArtifactPlugin() override;
    int Option(const char*) override;
    int Load(IQuerier*) override;
    int Start() override;
    int Stop() override;
    int Unload() override;
    bool Asset(const std::string&, std::string*, std::string*) const override;
    dataset::Json Tools(const std::string& principal) const override;
    dataset::Json Invoke(const std::string& principal, const std::string& tool,
                         const dataset::Value& arguments) override;

 private:
    dataset::Json Capture(const std::string& principal, const std::string& result);
    dataset::Json TaskCall(const std::string& operation, const dataset::Value& arguments);
    dataset::Json SaveTaskReport(const std::string& principal, const dataset::Value& arguments, const Quota& quota);
    void ExportLoop();
    void StartExports();
    void StopExports();
    IQuerier* querier_ = nullptr;
    IAccessGateway* gateway_ = nullptr;
    std::string state_path_, web_root_, chromium_executable_;
    std::string task_upstream_;
    dataset::Json contract_;
    std::map<std::string, Grant> grants_;
    std::unique_ptr<ArtifactStore> store_;
    std::mutex save_mutex_, render_mutex_;
    std::mutex export_mutex_;
    std::condition_variable export_ready_;
    std::thread export_worker_;
    std::string exporting_;
    bool stopping_ = false;
    std::atomic<bool> export_cancel_{false};
};
}  // namespace flowsql::artifacts
