// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <services/diagnosis_workspace/auth.h>

#include <cassert>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace flowsql::workspace;

template <class Function>
void Rejected(const char* code, Function action) {
    try {
        action();
        assert(false);
    } catch (const AuthError& error) {
        assert(error.code == code);
    }
}

int main() {
    char directory[] = "/tmp/flowsql-workspace-auth-XXXXXX";
    assert(mkdtemp(directory));
    const std::string path = std::string(directory) + "/auth.json";
    const std::string alice_secret(40, 'a'), bob_secret(40, 'b');
    setenv("AUTH_TEST_ALICE_LOGIN", alice_secret.c_str(), 1);
    setenv("AUTH_TEST_BOB_LOGIN", bob_secret.c_str(), 1);
    setenv("AUTH_TEST_ALICE_DATA", "private-alice-data-credential", 1);
    setenv("AUTH_TEST_BOB_DATA", "private-bob-data-credential", 1);
    setenv("AUTH_TEST_ALICE_AGENT", "private-alice-agent-credential", 1);
    setenv("AUTH_TEST_BOB_AGENT", "private-bob-agent-credential", 1);
    const auto configure = [&](bool secure, const std::string& origin) {
        std::ofstream(path) << "{\"origins\":[\"" << origin << "\"],\"secure_cookie\":" << (secure ? "true" : "false")
                            << R"(,"ttl_seconds":60,"bindings":[
            {"principal":"alice","display_name":"Alice","login_secret_env":"AUTH_TEST_ALICE_LOGIN",
             "data_token_env":"AUTH_TEST_ALICE_DATA","agent_token_env":"AUTH_TEST_ALICE_AGENT"},
            {"principal":"bob","display_name":"Bob","login_secret_env":"AUTH_TEST_BOB_LOGIN",
             "data_token_env":"AUTH_TEST_BOB_DATA","agent_token_env":"AUTH_TEST_BOB_AGENT"}]})";
    };
    int64_t now = 1000;
    WorkspaceAuth auth([&] { return now; });
    assert(!auth.Configured());
    auth.Load("");
    assert(!auth.Configured());
    configure(false, "http://localhost:8081");
    auth.Load(path);
    assert(auth.Configured());
    httplib::Request request;
    request.method = "POST";
    request.set_header("Host", "localhost:8081");
    request.set_header("Origin", "http://localhost:8081");
    request.set_header("Content-Type", "application/json");
    assert(!auth.Current(request));
    request.set_header("Authorization", "Bearer private-alice-data-credential");
    Rejected("LOGIN_REQUIRED", [&] { auth.Require(request); });
    httplib::Response response;
    request.body = R"({"principal":"alice","secret":"wrong"})";
    Rejected("INVALID_CREDENTIAL", [&] { auth.Login(request, response); });
    request.body = "{\"principal\":\"alice\",\"secret\":\"" + alice_secret + "\",\"data_token\":\"evil\"}";
    Rejected("INVALID_REQUEST", [&] { auth.Login(request, response); });
    request.body = "{\"principal\":\"alice\",\"secret\":\"" + alice_secret + "\"}";
    auto other = request;
    other.headers.erase("Origin");
    Rejected("ORIGIN_FORBIDDEN", [&] { auth.Login(other, response); });
    other.set_header("Origin", "https://evil.example");
    Rejected("ORIGIN_FORBIDDEN", [&] { auth.Login(other, response); });
    other = request;
    other.headers.erase("Host");
    other.set_header("Host", "attacker.example");
    Rejected("ORIGIN_FORBIDDEN", [&] { auth.Login(other, response); });
    auth.Login(request, response);
    const auto cookie = response.get_header_value("Set-Cookie");
    assert(cookie.find("HttpOnly") != std::string::npos && cookie.find("SameSite=Lax") != std::string::npos);
    assert(cookie.find("Path=/") != std::string::npos && cookie.find("Max-Age=60") != std::string::npos);
    assert(cookie.find("Secure") == std::string::npos && cookie.find("alice") == std::string::npos);
    assert(response.body.find("Alice") != std::string::npos && response.body.find("private-") == std::string::npos);
    assert(response.body.find(alice_secret) == std::string::npos);
    const auto cookie_header = cookie.substr(0, cookie.find(';'));
    request.set_header("Cookie", cookie_header);
    auto identity = auth.Require(request);
    assert(identity.principal == "alice" && identity.data_token == "private-alice-data-credential");
    assert(identity.agent_token == "private-alice-agent-credential");
    auto forged = request;
    forged.headers.erase("Cookie");
    forged.set_header("Cookie", "flowsql_diagnosis_session=" + std::string(64, '0'));
    Rejected("LOGIN_REQUIRED", [&] { auth.Require(forged); });
    forged = request;
    forged.headers.erase("Host");
    forged.set_header("Host", "attacker.example");
    Rejected("ORIGIN_FORBIDDEN", [&] { auth.Require(forged); });
    httplib::Response repeated;
    auth.Login(request, repeated);
    const auto replacement = repeated.get_header_value("Set-Cookie");
    assert(replacement != cookie);
    Rejected("LOGIN_REQUIRED", [&] { auth.Require(request); });  // Login rotates the browser session.
    request.headers.erase("Cookie");
    request.set_header("Cookie", replacement.substr(0, replacement.find(';')));
    assert(auth.Require(request).principal == "alice");
    auto bob = request;
    bob.headers.erase("Cookie");
    bob.body = "{\"principal\":\"bob\",\"secret\":\"" + bob_secret + "\"}";
    httplib::Response bob_response;
    auth.Login(bob, bob_response);
    const auto bob_cookie = bob_response.get_header_value("Set-Cookie");
    bob.set_header("Cookie", bob_cookie.substr(0, bob_cookie.find(';')));
    assert(auth.Require(bob).data_token == "private-bob-data-credential");
    assert(auth.Require(request).principal == "alice");
    std::vector<std::thread> readers;
    for (int i = 0; i < 8; ++i) readers.emplace_back([&] { assert(auth.Require(request).principal == "alice"); });
    for (auto& reader : readers) reader.join();
    auth.Logout(request, response);
    assert(response.get_header_value("Set-Cookie").find("Max-Age=0") != std::string::npos);
    Rejected("LOGIN_REQUIRED", [&] { auth.Require(request); });
    assert(auth.Require(bob).principal == "bob");
    now += 60;
    Rejected("LOGIN_REQUIRED", [&] { auth.Require(bob); });
    WorkspaceAuth restarted;
    restarted.Load(path);
    Rejected("LOGIN_REQUIRED", [&] { restarted.Require(bob); });
    configure(false, "http://public.example");
    Rejected("SETUP_INVALID", [&] {
        WorkspaceAuth invalid;
        invalid.Load(path);
    });
    configure(false, "https://workspace.example");
    Rejected("SETUP_INVALID", [&] {
        WorkspaceAuth invalid;
        invalid.Load(path);
    });
    configure(true, "https://workspace.example");
    WorkspaceAuth secure;
    secure.Load(path);
    request.headers.clear();
    request.set_header("Host", "workspace.example");
    request.set_header("Origin", "https://workspace.example");
    request.set_header("Content-Type", "application/json");
    response = httplib::Response();
    secure.Login(request, response);
    assert(response.get_header_value("Set-Cookie").find("; Secure") != std::string::npos);
    const auto first_secure_cookie = response.get_header_value("Set-Cookie");
    for (int i = 1; i < 1024; ++i) secure.Login(request, response);
    Rejected("SESSION_LIMIT", [&] { secure.Login(request, response); });
    request.set_header("Cookie", first_secure_cookie.substr(0, first_secure_cookie.find(';')));
    assert(secure.Require(request).principal == "alice");
    secure.Logout(request, response);
    secure.Login(request, response);
    unsetenv("AUTH_TEST_ALICE_LOGIN");
    Rejected("SETUP_INVALID", [&] {
        WorkspaceAuth invalid;
        invalid.Load(path);
    });
    std::puts("PASS workspace identity, delegation, origin, session rotation/expiry/logout and cookie transport");
}
