// Sharded appinfo (appcache/appinfo/appinfo_XX.vdf, magic 0x0756442A) as Steam
// 1797451042 writes it, with no appinfo.vdf next to it.
#include "autocloud_scan.h"
#include "autocloud_util.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using AutoCloudUtil::AppInfoShardLookup;

namespace {

struct Kv {
    std::vector<std::string>& strings;
    std::vector<uint8_t> out;

    uint32_t Key(const std::string& key) {
        for (size_t i = 0; i < strings.size(); ++i)
            if (strings[i] == key) return static_cast<uint32_t>(i);
        strings.push_back(key);
        return static_cast<uint32_t>(strings.size() - 1);
    }
    void U32(uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
    Kv& Section(const std::string& key) { out.push_back(0x00); U32(Key(key)); return *this; }
    Kv& Str(const std::string& key, const std::string& value) {
        out.push_back(0x01); U32(Key(key));
        out.insert(out.end(), value.begin(), value.end());
        out.push_back(0);
        return *this;
    }
    Kv& Int(const std::string& key, int32_t value) {
        out.push_back(0x02); U32(Key(key)); U32(static_cast<uint32_t>(value));
        return *this;
    }
    Kv& End() { out.push_back(0x08); return *this; }
};

struct App {
    uint32_t id;
    std::vector<uint8_t> kv;
    uint32_t extraIndexBytes;
};

void Put32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

std::vector<uint8_t> Shard(uint32_t index, uint32_t count, const std::vector<std::string>& strings,
                           const std::vector<App>& apps) {
    std::vector<uint8_t> idx, data, table;
    for (const auto& app : apps) {
        Put32(idx, app.id);
        Put32(idx, static_cast<uint32_t>(data.size()));
        Put32(idx, static_cast<uint32_t>(20 + app.kv.size()));
        Put32(idx, app.extraIndexBytes);
        idx.insert(idx.end(), app.extraIndexBytes, 0xab);
        data.insert(data.end(), 20, 0x5a);  // record hash; the reader doesn't check it
        data.insert(data.end(), app.kv.begin(), app.kv.end());
    }
    for (const auto& s : strings) {
        table.insert(table.end(), s.begin(), s.end());
        table.push_back(0);
    }
    std::vector<uint8_t> b;
    Put32(b, AutoCloudUtil::kAppInfoShardMagic);
    Put32(b, 1);
    Put32(b, index);
    Put32(b, count);
    Put32(b, static_cast<uint32_t>(apps.size()));
    Put32(b, static_cast<uint32_t>(idx.size()));
    Put32(b, static_cast<uint32_t>(strings.size()));
    Put32(b, static_cast<uint32_t>(table.size()));
    Put32(b, static_cast<uint32_t>(data.size()));
    b.insert(b.end(), 8, 0);
    b.insert(b.end(), idx.begin(), idx.end());
    b.insert(b.end(), table.begin(), table.end());
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

void Write(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

fs::path ShardPath(const fs::path& steam, uint32_t shard) {
    char name[32];
    std::snprintf(name, sizeof(name), "appinfo_%02x.vdf", shard);
    return steam / "appcache" / "appinfo" / name;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3) {
        // Real Steam folder: <steam path> <app id>.
        const uint32_t appId = static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 10));
        const auto rules = AutoCloudScan::GetRules(argv[1], appId, 0);
        std::cout << "name='" << AutoCloudScan::GetAppName(argv[1], appId) << "' rules=" << rules.size()
                  << " overrides=" << AutoCloudScan::GetRootOverrides(argv[1], appId).size() << '\n';
        for (const auto& r : rules)
            std::cout << "  cloudRoot=" << r.cloudRoot << " root=" << r.root << " path=" << r.resolvedPath
                      << " pattern=" << r.pattern << '\n';
        return rules.empty() ? 1 : 0;
    }

    auto pattern = (fs::temp_directory_path() / "cloudredirect-appinfo-XXXXXX").string();
    const char* dir = mkdtemp(pattern.data());
    assert(dir);
    const fs::path root(dir);
    const fs::path steam = root / "Steam";
    setenv("HOME", (root / "home").c_str(), 1);
    fs::create_directories(steam / "appcache" / "appinfo");
    fs::create_directories(steam / "config");

    // One game with save rules in shard 0x85, a DLC with a longer index entry in
    // shard 0x03, the other shards empty or absent.
    std::vector<std::string> gameStrings;
    Kv game{gameStrings, {}};
    game.Section("appinfo").Int("appid", 367520)
        .Section("common").Str("name", "Hollow Knight").Str("type", "Game").End()
        .Section("ufs").Int("quota", 10000000).Int("maxnumfiles", 16)
        .Section("savefiles").Section("0")
            .Str("root", "WinAppDataLocalLow").Str("path", "Team Cherry/Hollow Knight").Str("pattern", "*.dat")
        .End().End()
        .Section("rootoverrides").Section("0")
            .Str("root", "WinAppDataLocalLow").Str("os", "Linux").Str("oscompare", "=")
            .Str("useinstead", "LinuxHome")
            .Section("pathtransforms").Section("0")
                .Str("find", "Team Cherry/Hollow Knight")
                .Str("replace", ".config/unity3d/Team Cherry/Hollow Knight")
            .End().End()
        .End().End()
        .End()  // ufs
        .End()  // appinfo
        .End();
    std::vector<std::string> dlcStrings;
    Kv dlc{dlcStrings, {}};
    dlc.Section("appinfo").Int("appid", 1118262).Section("common").Str("name", "Some DLC").End().End().End();

    for (uint32_t shard = 0; shard < 256; ++shard) {
        if (shard == 0x85)
            Write(ShardPath(steam, shard), Shard(shard, 256, gameStrings, {{367520, game.out, 64}}));
        else if (shard == 0x03)
            Write(ShardPath(steam, shard), Shard(shard, 256, dlcStrings, {{1118262, dlc.out, 72}}));
        else if (shard % 7 != 0)  // Steam writes no file for some empty shards, 00 included
            Write(ShardPath(steam, shard), Shard(shard, 256, {}, {}));
    }
    assert(!fs::exists(ShardPath(steam, 0)));

    assert(AutoCloudScan::GetAppName(steam.string(), 367520) == "Hollow Knight");
    assert(AutoCloudScan::GetAppName(steam.string(), 1118262) == "Some DLC");
    assert(AutoCloudScan::GetAppName(steam.string(), 4242).empty());

    const auto rules = AutoCloudScan::GetRules(steam.string(), 367520, 0);
    assert(rules.size() == 1);
    assert(rules[0].cloudRoot == "WinAppDataLocalLow");
    assert(rules[0].pattern == "*.dat");
    // Native Linux applies the Linux override.
    assert(rules[0].root == "LinuxHome");
    assert(rules[0].path == "Team Cherry/Hollow Knight");
    assert(rules[0].resolvedPath == ".config/unity3d/Team Cherry/Hollow Knight");

    const auto overrides = AutoCloudScan::GetRootOverrides(steam.string(), 367520);
    assert(overrides.size() == 1 && overrides[0].useInstead == "LinuxHome");
    assert(AutoCloudScan::GetRules(steam.string(), 1118262, 0).empty());
    assert(AutoCloudScan::GetRules(steam.string(), 4242, 0).empty());

    // Damaged or foreign shards never yield a tree.
    std::vector<AutoCloudUtil::AppInfoKVNode> tree;
    uint32_t declared = 0;
    auto good = Shard(0x85, 256, gameStrings, {{367520, game.out, 64}});
    assert(AutoCloudUtil::FindAppInAppInfoShard(good, 0x85, 367520, declared, tree) ==
           AppInfoShardLookup::Found);
    assert(declared == 256 && !tree.empty());
    assert(AutoCloudUtil::FindAppInAppInfoShard(good, 0x85, 1, declared, tree) == AppInfoShardLookup::NotHere);
    assert(AutoCloudUtil::FindAppInAppInfoShard(good, 0x84, 367520, declared, tree) ==
           AppInfoShardLookup::Invalid);
    auto truncated = good;
    truncated.pop_back();
    assert(AutoCloudUtil::FindAppInAppInfoShard(truncated, 0x85, 367520, declared, tree) ==
           AppInfoShardLookup::Invalid);
    auto oldMagic = good;
    oldMagic[0] = 0x29;
    assert(AutoCloudUtil::FindAppInAppInfoShard(oldMagic, 0x85, 367520, declared, tree) ==
           AppInfoShardLookup::Invalid);
    auto oversizedRecord = good;
    oversizedRecord[44 + 8] = 0xff;  // data size of the only entry
    assert(AutoCloudUtil::FindAppInAppInfoShard(oversizedRecord, 0x85, 367520, declared, tree) ==
           AppInfoShardLookup::Invalid);

    // A damaged shard ahead of the app stops the search instead of reading past it.
    Write(ShardPath(steam, 0x10), truncated);
    assert(AutoCloudScan::GetAppName(steam.string(), 367520).empty());

    fs::remove_all(root);
    std::cout << "sharded appinfo checks passed\n";
    return 0;
}
