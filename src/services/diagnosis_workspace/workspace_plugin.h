// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <common/iplugin.h>
#include <httplib.h>
#include <string>
#include <thread>
#include "auth.h"

namespace flowsql::workspace {
// Framework-hosted browser adapter with server-side credential delegation.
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
    void Bootstrap(const httplib::Request&, httplib::Response&);
    httplib::Request Delegated(const httplib::Request&, bool agent = false);
    WorkspaceAuth auth_;
    httplib::Server server_;
    std::thread thread_;
    std::string host_ = "127.0.0.1", static_dir_ = "diagnosis";
    std::string data_url_, agent_url_, exploration_url_, auth_file_;
    std::string frame_ancestors_ = "frame-ancestors 'self'";
    int port_ = 18920;
};
}  // namespace flowsql::workspace
