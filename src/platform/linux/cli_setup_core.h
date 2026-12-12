#pragma once
// Parts of "cloud_redirect_cli setup" that need no terminal or network.

#include "http_util.h"
#include "json.h"
#include "sha256_hmac.h"

#include <cctype>
#include <string>
#include <utility>
#include <vector>

namespace CliSetup {

inline std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && isspace((unsigned char)s[b])) ++b;
    while (e > b && isspace((unsigned char)s[e - 1])) --e;
    return s.substr(b, e - b);
}

// ── OAuth ───────────────────────────────────────────────────────────────

inline std::string PkceChallenge(const std::string& verifier) {
    auto digest = crypto::Sha256(verifier);
    std::string out = crypto::Base64Encode(digest.data(), digest.size());
    for (char& c : out) {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
    }
    while (!out.empty() && out.back() == '=') out.pop_back();
    return out;
}

inline std::string BuildQuery(const std::vector<std::pair<std::string, std::string>>& params) {
    std::string out;
    for (const auto& [key, value] : params) {
        if (!out.empty()) out += '&';
        out += key + "=" + HttpUtil::UrlEncode(value);
    }
    return out;
}

enum class CallbackStatus { Ok, NotACallback, WrongState, Denied };

// Accepts the full address from the browser, its path, or just the query.
inline CallbackStatus ParseCallback(const std::string& input, const std::string& expectedState,
                                    std::string& outCode, std::string& outError) {
    outCode.clear();
    outError.clear();

    std::string query = Trim(input);
    size_t question = query.find('?');
    if (question != std::string::npos) query.erase(0, question + 1);
    size_t fragment = query.find('#');
    if (fragment != std::string::npos) query.resize(fragment);

    std::string code, state, error;
    size_t pos = 0;
    while (pos <= query.size()) {
        size_t end = query.find('&', pos);
        if (end == std::string::npos) end = query.size();
        std::string pair = query.substr(pos, end - pos);
        pos = end + 1;
        size_t eq = pair.find('=');
        if (eq == std::string::npos) continue;
        std::string key = pair.substr(0, eq);
        std::string value = HttpUtil::UrlDecode(pair.substr(eq + 1));
        if (key == "code") code = value;
        else if (key == "state") state = value;
        else if (key == "error") error = value;
    }

    if (code.empty() && error.empty()) return CallbackStatus::NotACallback;
    if (state != expectedState) return CallbackStatus::WrongState;
    if (!error.empty()) {
        outError = error;
        return CallbackStatus::Denied;
    }
    outCode = code;
    return CallbackStatus::Ok;
}

// ── R2 ──────────────────────────────────────────────────────────────────

// Accepts the 32-character account ID or the S3 API address Cloudflare shows.
// Addresses with a jurisdiction (<id>.eu.r2...) also need outEndpoint.
inline bool ParseR2Account(const std::string& input, std::string& outAccountId,
                           std::string& outEndpoint) {
    outAccountId.clear();
    outEndpoint.clear();

    std::string host = Trim(input);
    size_t scheme = host.find("://");
    if (scheme != std::string::npos) host.erase(0, scheme + 3);
    size_t slash = host.find('/');
    if (slash != std::string::npos) host.resize(slash);

    size_t dot = host.find('.');
    std::string id = host.substr(0, dot);
    if (id.size() != 32) return false;
    for (char c : id)
        if (!isxdigit((unsigned char)c)) return false;

    if (dot != std::string::npos) {
        const std::string suffix = ".r2.cloudflarestorage.com";
        if (host.size() < id.size() + suffix.size() ||
            host.compare(host.size() - suffix.size(), suffix.size(), suffix) != 0)
            return false;
        if (host != id + suffix) outEndpoint = "https://" + host;
    }
    outAccountId = id;
    return true;
}

// ── config.json ─────────────────────────────────────────────────────────

// Select a provider while keeping every unrelated setting. Returns false if the
// existing text is not a JSON object, so a damaged file is never overwritten.
inline bool UpdateConfig(const std::string& existing, const std::string& provider,
                         const std::string& folderPath, std::string& outJson) {
    Json::Value root = Json::Object();
    if (!Trim(existing).empty()) {
        root = Json::Parse(existing);
        if (root.type != Json::Type::Object) return false;
    }

    root.objVal["provider"] = Json::String(provider);

    // Setup writes credentials to the default file names. An explicit path (for
    // example one copied from another PC) would win over them, so drop it.
    root.objVal.erase("token_path");
    auto paths = root.objVal.find("token_paths");
    if (paths != root.objVal.end() && paths->second.type == Json::Type::Object) {
        paths->second.objVal.erase(provider);
        if (paths->second.objVal.empty()) root.objVal.erase(paths);
    }

    if (provider == "folder") {
        root.objVal["sync_path"] = Json::String(folderPath);
        root.objVal["sync_folder_path"] = Json::String(folderPath);  // shown by the Linux app
    }

    outJson = Json::Stringify(root) + "\n";
    return true;
}

struct StatsOptions {
    bool playtime = false;
    bool achievements = false;
};

// What the library would do with this config: both are off unless turned on,
// and stats_sync_enabled=false overrides them.
inline StatsOptions ReadStatsOptions(const std::string& configJson) {
    StatsOptions options;
    const Json::Value root = Json::Parse(configJson);
    if (root["stats_sync_enabled"].type == Json::Type::Bool && !root["stats_sync_enabled"].boolean())
        return options;
    options.playtime = root["sync_playtime"].boolean();
    options.achievements = root["sync_achievements"].boolean();
    return options;
}

inline bool UpdateStatsOptions(const std::string& existing, const StatsOptions& options,
                               std::string& outJson) {
    Json::Value root = Json::Parse(existing);
    if (root.type != Json::Type::Object) return false;
    auto set = [&](const char* key, bool value) {
        Json::Value v;
        v.type = Json::Type::Bool;
        v.boolVal = value;
        root.objVal[key] = v;
    };
    // Only lift the master switch; the app treats it as on by default.
    if (options.playtime || options.achievements) set("stats_sync_enabled", true);
    set("sync_playtime", options.playtime);
    set("sync_achievements", options.achievements);
    outJson = Json::Stringify(root) + "\n";
    return true;
}

} // namespace CliSetup
