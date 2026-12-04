// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <httplib.h>
#include <string>
namespace flowsql::web {
inline bool IsWorkspacePath(const std::string& path) {
    return path == "/diagnosis" || path.rfind("/diagnosis/", 0) == 0 || path.rfind("/agent/", 0) == 0 ||
           path.rfind("/workspace/", 0) == 0 || path.rfind("/data-access/", 0) == 0;
}
inline void ProxyWorkspace(const std::string& upstream, const httplib::Request& req, httplib::Response& res) {
    if (upstream.empty()) {
        res.status = 503;
        res.set_content(R"({"error":{"code":"WORKSPACE_NOT_CONFIGURED"}})", "application/json");
        return;
    }
    httplib::Client client(upstream);
    client.set_connection_timeout(3);
    client.set_read_timeout(70);
    client.set_write_timeout(5);
    httplib::Request forward;
    forward.method = req.method;
    forward.path = req.target;
    forward.body = req.body;
    for (const auto* name : {"Cookie", "Origin", "Host", "Accept", "Content-Type", "Last-Event-ID"})
        if (req.has_header(name)) forward.set_header(name, req.get_header_value(name));
    auto result = client.send(forward);
    if (!result) {
        res.status = 503;
        res.set_content(R"({"error":{"code":"WORKSPACE_UNAVAILABLE"}})", "application/json");
        return;
    }
    res.status = result->status;
    res.body = result->body;
    for (const auto* name :
         {"Content-Type", "Cache-Control", "Content-Security-Policy", "Referrer-Policy", "Set-Cookie"})
        if (result->has_header(name)) res.set_header(name, result->get_header_value(name));
}
}  // namespace flowsql::web
