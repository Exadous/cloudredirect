#include "unpushed_batch.h"

#include "file_util.h"
#include "json.h"
#include "log.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>

namespace UnpushedBatch {
namespace {

std::string g_root;
std::mutex g_mutex;

std::string RecordPath(uint32_t accountId, uint32_t appId) {
    return g_root + std::to_string(accountId) + "/" + std::to_string(appId) +
           "/unpushed_batch.cloudredirect";
}

// 64-bit values are written as decimal strings: Json numbers are doubles.
Json::Value U64(uint64_t v) { return Json::String(std::to_string(v)); }

uint64_t ReadU64(const Json::Value& v) {
    if (v.type == Json::Type::Number) return static_cast<uint64_t>(v.numVal);
    if (v.type != Json::Type::String) return 0;
    try {
        return std::stoull(v.str());
    } catch (...) {
        return 0;
    }
}

std::string ToHex(const std::vector<uint8_t>& bytes) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        out.push_back(kDigits[b >> 4]);
        out.push_back(kDigits[b & 0xF]);
    }
    return out;
}

std::vector<uint8_t> FromHex(const std::string& hex) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::vector<uint8_t> out;
    if (hex.size() % 2 != 0) return out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        int hi = nibble(hex[i]), lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return {};
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}

std::optional<Record> LoadUnlocked(uint32_t accountId, uint32_t appId) {
    if (g_root.empty()) return std::nullopt;
    std::ifstream in(FileUtil::Utf8ToPath(RecordPath(accountId, appId)), std::ios::binary);
    if (!in) return std::nullopt;
    std::string text((std::istreambuf_iterator<char>(in)), {});
    auto root = Json::Parse(text);
    if (root.type != Json::Type::Object || !root.has("cn")) {
        LOG("[Unpushed] app %u: unreadable record, ignoring", appId);
        return std::nullopt;
    }

    Record r;
    r.cn = ReadU64(root["cn"]);
    if (root.has("build_id")) r.buildId = ReadU64(root["build_id"]);
    if (root.has("uploads") && root["uploads"].type == Json::Type::Array) {
        for (const auto& item : root["uploads"].arrVal) {
            if (item.type != Json::Type::Object || !item.has("name")) continue;
            const std::string& name = item["name"].str();
            if (name.empty()) continue;
            CloudIntercept::UploadFileMeta meta;
            meta.sha = FromHex(item["sha"].str());
            meta.size = ReadU64(item["size"]);
            meta.timestamp = ReadU64(item["timestamp"]);
            r.uploads[name] = std::move(meta);
            if (item.has("platforms"))
                r.platforms[name] = static_cast<uint32_t>(ReadU64(item["platforms"]));
        }
    }
    if (root.has("deletes") && root["deletes"].type == Json::Type::Array) {
        for (const auto& item : root["deletes"].arrVal) {
            if (item.type == Json::Type::String && !item.str().empty())
                r.deletes.insert(item.str());
        }
    }
    return r;
}

bool SaveUnlocked(uint32_t accountId, uint32_t appId, const Record& r) {
    if (g_root.empty()) {
        LOG("[Unpushed] app %u: not initialized, cannot record CN %llu",
            appId, (unsigned long long)r.cn);
        return false;
    }
    Json::Value root = Json::Object();
    root.objVal["cn"] = U64(r.cn);
    if (r.buildId) root.objVal["build_id"] = U64(*r.buildId);
    Json::Value uploads = Json::Array();
    for (const auto& [name, meta] : r.uploads) {
        Json::Value item = Json::Object();
        item.objVal["name"] = Json::String(name);
        item.objVal["sha"] = Json::String(ToHex(meta.sha));
        item.objVal["size"] = U64(meta.size);
        item.objVal["timestamp"] = U64(meta.timestamp);
        auto pt = r.platforms.find(name);
        if (pt != r.platforms.end()) item.objVal["platforms"] = U64(pt->second);
        uploads.arrVal.push_back(std::move(item));
    }
    root.objVal["uploads"] = std::move(uploads);
    Json::Value deletes = Json::Array();
    for (const auto& name : r.deletes) deletes.arrVal.push_back(Json::String(name));
    root.objVal["deletes"] = std::move(deletes);

    const std::string path = RecordPath(accountId, appId);
    std::error_code ec;
    std::filesystem::create_directories(FileUtil::Utf8ToPath(path).parent_path(), ec);
    if (ec) {
        LOG("[Unpushed] app %u: cannot create directory for %s: %s",
            appId, path.c_str(), ec.message().c_str());
        return false;
    }
    if (!FileUtil::AtomicWriteText(path, Json::Stringify(root))) {
        LOG("[Unpushed] app %u: failed to write %s", appId, path.c_str());
        return false;
    }
    return true;
}

} // namespace

void Init(const std::string& storageRoot) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_root = storageRoot;
    if (!g_root.empty() && g_root.back() != '/' && g_root.back() != '\\')
        g_root.push_back('/');
}

std::optional<Record> Load(uint32_t accountId, uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return LoadUnlocked(accountId, appId);
}

bool Exists(uint32_t accountId, uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_root.empty()) return false;
    std::error_code ec;
    return std::filesystem::exists(FileUtil::Utf8ToPath(RecordPath(accountId, appId)), ec);
}

bool Save(uint32_t accountId, uint32_t appId, const Record& record) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return SaveUnlocked(accountId, appId, record);
}

void ClearIfAtMost(uint32_t accountId, uint32_t appId, uint64_t cn) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto current = LoadUnlocked(accountId, appId);
    if (!current) return;
    if (current->cn > cn) return;  // a newer failed batch was recorded meanwhile
    std::error_code ec;
    std::filesystem::remove(FileUtil::Utf8ToPath(RecordPath(accountId, appId)), ec);
    LOG("[Unpushed] app %u: cleared (cloud now holds CN %llu)",
        appId, (unsigned long long)cn);
}

Record Merge(const Record& older, const Record& newer) {
    Record out = older;
    out.cn = (std::max)(older.cn, newer.cn);
    if (newer.buildId) out.buildId = newer.buildId;
    for (const auto& name : newer.deletes) {
        out.uploads.erase(name);
        out.platforms.erase(name);
        out.deletes.insert(name);
    }
    for (const auto& [name, meta] : newer.uploads) {
        out.deletes.erase(name);
        out.uploads[name] = meta;
        auto pt = newer.platforms.find(name);
        if (pt != newer.platforms.end()) out.platforms[name] = pt->second;
        else out.platforms.erase(name);
    }
    return out;
}

bool SaveMerged(uint32_t accountId, uint32_t appId, const Record& record) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto current = LoadUnlocked(accountId, appId);
    return SaveUnlocked(accountId, appId, current ? Merge(*current, record) : record);
}

} // namespace UnpushedBatch
