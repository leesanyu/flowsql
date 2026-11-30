// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "artifact_renderer.h"
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <chrono>

namespace flowsql::artifacts {
using namespace dataset;
namespace {
class Child {
 public:
    pid_t pid = -1;
    int socket = -1;
    bool reaped = false;
    ~Child() {
        if (socket >= 0) close(socket);
        if (pid > 0) {
            kill(-pid, SIGKILL);
            while (!reaped && waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
    }
};
}  // namespace
Json RunArtifactRenderer(const std::string& script, const Value& content, const RendererBudget& budget) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget.timeout_ms);
    const auto check = [&] {
        if (budget.cancel && budget.cancel->load())
            throw AccessError("EXPORT_CANCELLED", "export rendering cancelled", 409);
        if (std::chrono::steady_clock::now() >= end)
            throw AccessError("RENDER_TIMEOUT", "renderer exceeded execution budget", 408);
    };
    check();
    Child child;
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets))
        throw AccessError("RENDER_FAILED", "cannot create renderer channel", 500);
    child.socket = sockets[0];
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, sockets[1], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, sockets[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&actions, sockets[0]);
    posix_spawn_file_actions_addclose(&actions, sockets[1]);
    std::string path = "PATH=" + std::string(std::getenv("PATH") ? std::getenv("PATH") : "/usr/bin:/bin");
    char locale[] = "LANG=C.UTF-8";
    char* environment[] = {path.data(), locale, nullptr};
    char executable[] = "node";
    std::string heap = "--max-old-space-size=" + std::to_string(budget.heap_mb);
    char* argv[] = {executable, heap.data(), const_cast<char*>(script.c_str()), nullptr};
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attributes, 0);
    const int started = posix_spawnp(&child.pid, executable, &actions, &attributes, argv, environment);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    close(sockets[1]);
    if (started) {
        child.pid = -1;
        throw AccessError("RENDER_UNAVAILABLE", "installed Node renderer is unavailable", 503);
    }
    const auto input = Encode(content);
    std::string output;
    size_t sent = 0;
    bool writing = true;
    while (true) {
        check();
        pollfd fd{child.socket, short(POLLIN | (writing ? POLLOUT : 0)), 0};
        const auto ready = poll(&fd, 1, 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            throw AccessError("RENDER_FAILED", "renderer polling failed", 500);
        }
        if (writing && (fd.revents & POLLOUT)) {
            const auto n = send(child.socket, input.data() + sent, input.size() - sent, MSG_DONTWAIT | MSG_NOSIGNAL);
            if (n > 0)
                sent += n;
            else if (n < 0 && errno != EAGAIN && errno != EINTR)
                throw AccessError("RENDER_FAILED", "renderer input failed", 500);
            if (sent == input.size()) {
                shutdown(child.socket, SHUT_WR);
                writing = false;
            }
        }
        if (fd.revents & (POLLIN | POLLHUP | POLLERR)) {
            char buffer[16384];
            const auto n = recv(child.socket, buffer, sizeof(buffer), MSG_DONTWAIT);
            if (n == 0) break;
            if (n > 0) {
                output.append(buffer, n);
                if (output.size() > budget.output_bytes)
                    throw AccessError("RENDER_LIMIT", "renderer output exceeds budget", 413);
            } else if (errno != EAGAIN && errno != EINTR)
                throw AccessError("RENDER_FAILED", "renderer output failed", 500);
        }
    }
    int status;
    while (true) {
        const auto waited = waitpid(child.pid, &status, WNOHANG);
        if (waited == child.pid) break;
        if (waited < 0 && errno != EINTR) throw AccessError("RENDER_FAILED", "renderer process unavailable", 500);
        check();
        poll(nullptr, 0, 10);
    }
    child.reaped = true;
    Json value;
    value.Parse(output.data(), output.size());
    if (!value.HasParseError() && value.IsObject() && value.HasMember("error"))
        throw AccessError(Get(value["error"], "code"), Get(value["error"], "message"), 422);
    if (!WIFEXITED(status) || WEXITSTATUS(status) || value.HasParseError() || !value.IsObject())
        throw AccessError("RENDER_FAILED", "renderer failed", 500);
    return value;
}
}  // namespace flowsql::artifacts
