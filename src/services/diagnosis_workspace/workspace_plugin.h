// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <common/iplugin.h>
#include <httplib.h>
#include <string>
#include <thread>

namespace flowsql::workspace {
// Framework-hosted browser adapter. No model runtime or credential storage.
class WorkspacePlugin : public IPlugin {
 public:
    int Option(const char*) override;
    int Load(IQuerier*) override { return 0; }
    int Start() override;
    int Stop() override;
    int Unload() override { return 0; }

 private:
    void Proxy(const httplib::Request&, httplib::Response&);
    void Sources(const httplib::Request&, httplib::Response&);
    httplib::Server server_;
    std::thread thread_;
    std::string host_ = "127.0.0.1", static_dir_ = "diagnosis";
    std::string data_url_, agent_url_, exploration_url_;
    std::string frame_ancestors_ = "frame-ancestors 'self'";
    int port_ = 18920;
};
}  // namespace flowsql::workspace
