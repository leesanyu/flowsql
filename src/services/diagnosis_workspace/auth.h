// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <httplib.h>

#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace flowsql::workspace {
struct AuthError : std::runtime_error {
    std::string code;
    int status;
    AuthError(std::string code, std::string message, int status);
};
// Server-side delegation only. Never serialize these credentials into bootstrap.
struct WorkspaceIdentity {
    std::string principal, display_name, data_token, agent_token;
};

class WorkspaceAuth {
 public:
    using Clock = std::function<int64_t()>;
    explicit WorkspaceAuth(Clock clock = {});
    void Load(const std::string& path);
    bool Configured() const { return !bindings_.empty(); }
    std::optional<WorkspaceIdentity> Current(const httplib::Request& request);
    WorkspaceIdentity Require(const httplib::Request& request);
    void CheckWriteOrigin(const httplib::Request& request) const;
    void Login(const httplib::Request& request, httplib::Response& response);
    void Logout(const httplib::Request& request, httplib::Response& response);

 private:
    struct Binding {
        WorkspaceIdentity identity;
        std::string login_secret;
    };
    struct Session {
        size_t binding;
        int64_t expires_at;
    };
    void CheckHost(const httplib::Request& request) const;
    void Cookie(httplib::Response& response, const std::string& token, int64_t age) const;
    Clock clock_;
    std::vector<Binding> bindings_;
    std::vector<std::string> origins_;
    std::map<std::string, Session> sessions_;
    std::mutex mutex_;
    int64_t ttl_seconds_ = 28800;
    bool secure_cookie_ = false;
};
}  // namespace flowsql::workspace
