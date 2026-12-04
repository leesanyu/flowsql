// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "auth.h"

#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <set>

namespace flowsql::workspace {
namespace {
constexpr const char* kCookie = "flowsql_diagnosis_session";
std::string Hex(const unsigned char* bytes, size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (size_t i = 0; i < size; ++i) {
        text += digits[bytes[i] >> 4];
        text += digits[bytes[i] & 15];
    }
    return text;
}
std::string Digest(const std::string& token) {
    unsigned char bytes[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(token.data()), token.size(), bytes);
    return Hex(bytes, sizeof(bytes));
}
std::string SessionKey(const httplib::Request& request) {
    if (request.headers.count("Cookie") > 1) return {};
    const auto header = request.get_header_value("Cookie");
    size_t start = 0;
    std::string token;
    while (start < header.size()) {
        const auto end = header.find(';', start);
        auto part = header.substr(start, end == std::string::npos ? end : end - start);
        const auto first = part.find_first_not_of(" \t");
        if (first != std::string::npos) part.erase(0, first);
        const std::string prefix = std::string(kCookie) + "=";
        if (part.rfind(prefix, 0) == 0) {
            if (!token.empty()) return {};
            token = part.substr(prefix.size());
            if (!std::regex_match(token, std::regex("[a-f0-9]{64}"))) return {};
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return token.empty() ? "" : Digest(token);
}
bool Keys(const rapidjson::Value& value, std::initializer_list<const char*> keys) {
    if (!value.IsObject() || value.MemberCount() != keys.size()) return false;
    std::set<std::string> remaining(keys.begin(), keys.end());
    for (const auto& item : value.GetObject())
        if (!remaining.erase(item.name.GetString())) return false;
    return remaining.empty();
}
bool Text(const rapidjson::Value& value, size_t limit) {
    if (!value.IsString() || !value.GetStringLength() || value.GetStringLength() > limit) return false;
    const std::string text(value.GetString(), value.GetStringLength());
    return std::none_of(text.begin(), text.end(), [](unsigned char c) { return c < 32 || c == 127; });
}
[[noreturn]] void InvalidSetup() { throw AuthError("SETUP_INVALID", "诊断登录配置或凭证无效，请检查部署配置", 503); }
std::string Secret(const rapidjson::Value& name, size_t minimum) {
    if (!Text(name, 128) || !std::regex_match(name.GetString(), std::regex("[A-Z_][A-Z_0-9]*"))) InvalidSetup();
    const auto* value = std::getenv(name.GetString());
    if (!value) InvalidSetup();
    const std::string secret(value);
    if (secret.size() < minimum || secret.size() > 4096 ||
        std::any_of(secret.begin(), secret.end(), [](unsigned char c) { return c <= 32 || c == 127; }))
        InvalidSetup();
    return secret;
}
void Content(httplib::Response& response, const WorkspaceIdentity* identity) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("auth_state");
    writer.String(identity ? "authenticated" : "login_required");
    if (identity) {
        writer.Key("principal");
        writer.StartObject();
        writer.Key("id");
        writer.String(identity->principal.c_str());
        writer.Key("display_name");
        writer.String(identity->display_name.c_str());
        writer.EndObject();
    }
    writer.EndObject();
    response.set_header("Cache-Control", "no-store");
    response.set_content(buffer.GetString(), "application/json");
}
}  // namespace

AuthError::AuthError(std::string code, std::string message, int status)
    : std::runtime_error(std::move(message)), code(std::move(code)), status(status) {}

WorkspaceAuth::WorkspaceAuth(Clock clock)
    : clock_(clock ? std::move(clock) : [] {
          return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
              .count();
      }) {}

void WorkspaceAuth::Load(const std::string& path) {
    if (path.empty()) return;
    std::ifstream file(path);
    if (!file) InvalidSetup();
    std::string text(65537, '\0');
    file.read(text.data(), text.size());
    text.resize(file.gcount());
    if (text.size() > 65536) InvalidSetup();
    rapidjson::Document config;
    config.Parse(text.data(), text.size());
    if (config.HasParseError() || !Keys(config, {"origins", "secure_cookie", "ttl_seconds", "bindings"}) ||
        !config["secure_cookie"].IsBool() || !config["ttl_seconds"].IsInt64() ||
        config["ttl_seconds"].GetInt64() < 60 || config["ttl_seconds"].GetInt64() > 86400 ||
        !config["origins"].IsArray() || config["origins"].Empty() || config["origins"].Size() > 16 ||
        !config["bindings"].IsArray() || config["bindings"].Empty() || config["bindings"].Size() > 64)
        InvalidSetup();
    const bool secure = config["secure_cookie"].GetBool();
    std::vector<std::string> origins;
    for (const auto& item : config["origins"].GetArray()) {
        if (!Text(item, 256) ||
            !std::regex_match(item.GetString(), std::regex(R"(https?://[a-zA-Z0-9.-]+(:[0-9]{1,5})?)")))
            InvalidSetup();
        const std::string origin = item.GetString();
        if (secure ? origin.rfind("https://", 0) != 0
                   : !std::regex_match(origin, std::regex(R"(http://(localhost|127\.0\.0\.1)(:[0-9]{1,5})?)")))
            InvalidSetup();
        const auto colon = origin.find(':', origin.find("://") + 3);
        if (colon != std::string::npos &&
            (std::stoi(origin.substr(colon + 1)) < 1 || std::stoi(origin.substr(colon + 1)) > 65535))
            InvalidSetup();
        if (std::find(origins.begin(), origins.end(), origin) != origins.end()) InvalidSetup();
        origins.push_back(origin);
    }
    std::vector<Binding> bindings;
    std::set<std::string> principals;
    for (const auto& item : config["bindings"].GetArray()) {
        if (!Keys(item, {"principal", "display_name", "login_secret_env", "data_token_env", "agent_token_env"}) ||
            !Text(item["principal"], 128) || !Text(item["display_name"], 128) ||
            !std::regex_match(item["principal"].GetString(), std::regex("[A-Za-z0-9_.-]+")) ||
            !principals.insert(item["principal"].GetString()).second)
            InvalidSetup();
        bindings.push_back({{item["principal"].GetString(), item["display_name"].GetString(),
                             Secret(item["data_token_env"], 16), Secret(item["agent_token_env"], 16)},
                            Secret(item["login_secret_env"], 32)});
    }
    origins_ = std::move(origins);
    bindings_ = std::move(bindings);
    secure_cookie_ = secure;
    ttl_seconds_ = config["ttl_seconds"].GetInt64();
}

void WorkspaceAuth::CheckHost(const httplib::Request& request) const {
    if (!Configured()) throw AuthError("SETUP_REQUIRED", "管理员尚未配置诊断登录", 503);
    const auto host = request.get_header_value("Host");
    if (request.headers.count("Host") != 1 || std::none_of(origins_.begin(), origins_.end(), [&](const auto& origin) {
            return origin.substr(origin.find("://") + 3) == host;
        }))
        throw AuthError("ORIGIN_FORBIDDEN", "请求地址不在诊断部署范围内", 403);
}

void WorkspaceAuth::CheckWriteOrigin(const httplib::Request& request) const {
    CheckHost(request);
    const auto origin = request.get_header_value("Origin");
    const auto expected = std::string(secure_cookie_ ? "https://" : "http://") + request.get_header_value("Host");
    if (request.headers.count("Origin") != 1 || origin != expected ||
        std::find(origins_.begin(), origins_.end(), origin) == origins_.end())
        throw AuthError("ORIGIN_FORBIDDEN", "请从同一诊断页面提交操作", 403);
}

std::optional<WorkspaceIdentity> WorkspaceAuth::Current(const httplib::Request& request) {
    CheckHost(request);
    const auto key = SessionKey(request);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = sessions_.find(key);
    if (found == sessions_.end()) return std::nullopt;
    if (found->second.expires_at <= clock_()) {
        sessions_.erase(found);
        return std::nullopt;
    }
    return bindings_[found->second.binding].identity;
}

WorkspaceIdentity WorkspaceAuth::Require(const httplib::Request& request) {
    const auto identity = Current(request);
    if (!identity) throw AuthError("LOGIN_REQUIRED", "请登录诊断工作台", 401);
    return *identity;
}

void WorkspaceAuth::Cookie(httplib::Response& response, const std::string& token, int64_t age) const {
    response.headers.erase("Set-Cookie");
    response.set_header("Set-Cookie", std::string(kCookie) + "=" + token +
                                          "; Path=/; HttpOnly; SameSite=Lax; Max-Age=" + std::to_string(age) +
                                          (secure_cookie_ ? "; Secure" : ""));
}

void WorkspaceAuth::Login(const httplib::Request& request, httplib::Response& response) {
    CheckWriteOrigin(request);
    if (request.body.size() > 8192 || request.get_header_value("Content-Type").substr(0, 16) != "application/json")
        throw AuthError("INVALID_REQUEST", "请提交诊断账号和登录凭证", 400);
    rapidjson::Document input;
    input.Parse(request.body.data(), request.body.size());
    if (input.HasParseError() || !Keys(input, {"principal", "secret"}) || !Text(input["principal"], 128) ||
        !Text(input["secret"], 4096))
        throw AuthError("INVALID_REQUEST", "请提交诊断账号和登录凭证", 400);
    const std::string principal = input["principal"].GetString(), secret = input["secret"].GetString();
    const auto found = std::find_if(bindings_.begin(), bindings_.end(), [&](const auto& binding) {
        return binding.identity.principal == principal && secret.size() == binding.login_secret.size() &&
               CRYPTO_memcmp(secret.data(), binding.login_secret.data(), secret.size()) == 0;
    });
    if (found == bindings_.end()) throw AuthError("INVALID_CREDENTIAL", "诊断账号或登录凭证不正确", 401);
    unsigned char bytes[32];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) throw AuthError("SERVICE_UNAVAILABLE", "无法创建登录会话", 503);
    const auto token = Hex(bytes, sizeof(bytes));
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now = clock_();
        for (auto it = sessions_.begin(); it != sessions_.end();) {
            if (it->second.expires_at <= now)
                it = sessions_.erase(it);
            else
                ++it;
        }
        sessions_.erase(SessionKey(request));
        if (sessions_.size() >= 1024) throw AuthError("SESSION_LIMIT", "登录会话已达上限，请稍后再试", 429);
        sessions_.emplace(Digest(token), Session{static_cast<size_t>(found - bindings_.begin()), now + ttl_seconds_});
    }
    Cookie(response, token, ttl_seconds_);
    Content(response, &found->identity);
}

void WorkspaceAuth::Logout(const httplib::Request& request, httplib::Response& response) {
    CheckWriteOrigin(request);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sessions_.erase(SessionKey(request));
    }
    Cookie(response, "", 0);
    Content(response, nullptr);
}
}  // namespace flowsql::workspace
