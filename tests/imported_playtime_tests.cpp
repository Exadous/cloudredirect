// Two devices share one cloud. Minutes Steam had before CloudRedirect must show
// up on both, and must never be counted twice however often they take turns.
#include "stats_store.h"
#include "json.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>

#ifdef _WIN32
#include <windows.h>
static unsigned long ProcessId() { return GetCurrentProcessId(); }
#else
#include <unistd.h>
static unsigned long ProcessId() { return (unsigned long)getpid(); }
#endif

namespace fs = std::filesystem;

static constexpr uint32_t kApp = 1147560;
static constexpr uint32_t kAccount = 1;

static int g_failures = 0;

static void Expect(uint32_t actual, uint32_t expected, const char* what) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: expected %u, got %u\n", what, expected, actual);
    ++g_failures;
}

static std::string HostName() {
    char buf[256] = {};
#ifdef _WIN32
    DWORD len = sizeof(buf);
    if (!GetComputerNameA(buf, &len)) return "UNKNOWN";
#else
    if (gethostname(buf, sizeof(buf)) != 0) return "UNKNOWN";
#endif
    return buf;
}

static void ReplaceAll(std::string& text, const std::string& from, const std::string& to) {
    for (size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size())
        text.replace(at, from.size(), to);
}

// Every device runs in this process, so in its own view it carries the real host
// name. In the cloud it carries its own name.
static std::string Rename(std::string json, const std::string& from, const std::string& to) {
    ReplaceAll(json, "\"" + from + "\"", "\"" + to + "\"");
    return json;
}

struct Cloud {
    std::string app;   // this app's entry in the account blob
};

static uint32_t Total(const std::string& json) {
    return json.empty() ? 0u
        : (uint32_t)Json::Parse(json)["playtime"]["minutes_forever"].integer();
}

struct Device {
    std::string name;
    fs::path root;
    uint32_t steamMinutes;   // what Steam shows for the game

    Device(const char* deviceName, uint32_t minutes)
        : name(deviceName), steamMinutes(minutes) {
        root = fs::temp_directory_path() /
            ("cr-imported-playtime-" + std::to_string(ProcessId()) + "-" + name);
        ForgetStore();
    }
    ~Device() { std::error_code ec; fs::remove_all(root, ec); }

    void ForgetStore() {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "store");
        fs::create_directories(root / "steam" / "userdata" / std::to_string(kAccount) / "config");
    }

    // A session CloudRedirect recorded: Steam and the device's bucket both grow.
    void Play(Cloud& cloud, uint32_t minutes) {
        Json::Value app = Json::Parse(cloud.app);
        Json::Value& devices = app.objVal["playtime"].objVal["per_device"];
        if (!devices.has(name)) devices.objVal[name] = Json::Object();
        Json::Value& own = devices.objVal[name];
        for (const char* platform : {"windows", "mac", "linux"})
            if (!own.has(platform)) own.objVal[platform] = Json::Number(0);
        own.objVal["linux"] = Json::Number(own["linux"].integer() + minutes);
        cloud.app = Json::Stringify(app);
        steamMinutes += minutes;
    }

    // Start Steam once. Returns the minutes the game shows afterwards.
    uint32_t Start(Cloud& cloud, bool cloudReadable = true) {
        std::ofstream(root / "steam" / "userdata" / std::to_string(kAccount) / "config" / "localconfig.vdf")
            << "\"UserLocalConfigStore\"\n{\n\"Software\"\n{\n\"Valve\"\n{\n\"Steam\"\n{\n\"apps\"\n{\n\""
            << kApp << "\"\n{\n\"LastPlayed\"\t\t\"1700000000\"\n\"Playtime\"\t\t\""
            << steamMinutes << "\"\n}\n}\n}\n}\n}\n}\n";

        std::mutex mutex;
        std::condition_variable pushed;
        bool done = false;
        const std::string host = HostName();

        StatsStore::ResetForTesting();
        StatsStore::SetAccountIdProvider([] { return kAccount; });
        StatsStore::SetNamespacePredicate([](uint32_t) { return true; });
        StatsStore::SetCloudProvider(
            [&](std::unordered_map<uint32_t, std::string>& out) {
                if (!cloudReadable) return false;
                if (!cloud.app.empty()) out[kApp] = Rename(cloud.app, name, host);
                return true;
            },
            [&](const std::unordered_map<uint32_t, std::string>& all) {
                std::lock_guard<std::mutex> lock(mutex);
                auto it = all.find(kApp);
                if (it != all.end())
                    cloud.app = StatsStore::MergeAppStatsJson(cloud.app, Rename(it->second, host, name));
                done = true;
                pushed.notify_all();
            });
        StatsStore::Init((root / "store").string(), (root / "steam").string() +
            (char)fs::path::preferred_separator);
        StatsStore::SeedApps({kApp});

        std::unique_lock<std::mutex> lock(mutex);
        if (!pushed.wait_for(lock, std::chrono::seconds(5), [&] { return done; })) {
            std::fprintf(stderr, "%s: nothing was pushed\n", name.c_str());
            ++g_failures;
        }
        const uint32_t shown = StatsStore::Snapshot(kApp).playtime.minutesForever;
        if (shown > steamMinutes) steamMinutes = shown;   // the live push to Steam
        return shown;
    }
};

// 479 minutes on one device from before CloudRedirect, 4 on the other.
static void ImportReachesOtherDevice() {
    Cloud cloud;
    Device deck("deck", 479), pc("pc", 4);
    deck.Start(cloud);
    for (int i = 0; i < 4; ++i) {
        Expect(pc.Start(cloud), 479, "import on the other device");
        Expect(deck.Start(cloud), 479, "import on its own device");
    }
    deck.Play(cloud, 60);
    for (int i = 0; i < 3; ++i) {
        Expect(pc.Start(cloud), 539, "new session on the other device");
        Expect(deck.Start(cloud), 539, "new session on its own device");
    }
    pc.Play(cloud, 10);
    for (int i = 0; i < 3; ++i) {
        Expect(deck.Start(cloud), 549, "sessions of both devices, first");
        Expect(pc.Start(cloud), 549, "sessions of both devices, second");
    }
}

// The other device records a session before this one starts again. Steam here
// does not show it yet, so it must be added instead of taken out of the import.
static void OtherDevicePlaysFirst() {
    Cloud cloud;
    Device deck("deck", 479), pc("pc", 0);
    deck.Start(cloud);
    pc.Play(cloud, 10);
    Expect(deck.Start(cloud), 489, "session on the other device");
    pc.Play(cloud, 20);
    for (int i = 0; i < 3; ++i) {
        Expect(deck.Start(cloud), 509, "second session, own device");
        Expect(pc.Start(cloud), 509, "second session, other device");
    }
}

// The device with the smaller number starts first.
static void OrderDoesNotMatter() {
    Cloud cloud;
    Device deck("deck", 479), pc("pc", 4);
    pc.Start(cloud);
    Expect(deck.Start(cloud), 479, "other order, own device");
    Expect(pc.Start(cloud), 479, "other order, other device");
}

// Both Steam clients already show the same minutes: they are the same minutes.
static void SameMinutesAreCountedOnce() {
    Cloud cloud;
    Device deck("deck", 2367), pc("pc", 2017);
    pc.Start(cloud);
    pc.Play(cloud, 350);
    for (int i = 0; i < 3; ++i) {
        Expect(deck.Start(cloud), 2367, "same minutes, first device");
        Expect(pc.Start(cloud), 2367, "same minutes, second device");
    }
}

// The same between a Windows and a Linux device, straight through the merge.
static void PlatformsAreNotAddedTogether() {
    auto entry = [](const char* device, int windows, int linux_, int importedWindows, int importedLinux) {
        auto fields = [](int win, int lin) {
            return "{\"windows\":" + std::to_string(win) + ",\"mac\":0,\"linux\":" + std::to_string(lin) + "}";
        };
        return "{\"playtime\":{\"per_device\":{\"" + std::string(device) + "\":" + fields(windows, linux_) +
            "},\"imported\":" + fields(importedWindows, importedLinux) + "}}";
    };
    const std::string pc = entry("pc", 10, 0, 2000, 0), deck = entry("deck", 0, 60, 0, 2017);
    Expect(Total(StatsStore::MergeAppStatsJson(pc, deck)), 2087, "Windows and Linux import");
    Expect(Total(StatsStore::MergeAppStatsJson(deck, pc)), 2087, "Linux and Windows import");
    const std::string both = StatsStore::MergeAppStatsJson(pc, deck);
    Expect(Total(StatsStore::MergeAppStatsJson(both, both)), 2087, "merging twice");
}

// A device that lost its store and cannot read the cloud sees recorded minutes
// as leftover ones. It must not publish them as an import.
static void FailedCloudReadPublishesNothing() {
    Cloud cloud;
    Device deck("deck", 479), pc("pc", 4);
    deck.Start(cloud);
    deck.Play(cloud, 60);
    pc.Start(cloud);
    pc.ForgetStore();
    pc.Start(cloud, /*cloudReadable=*/false);
    Expect(Total(cloud.app), 539, "cloud after a failed read");
    Expect(deck.Start(cloud), 539, "other device after a failed read");
    Expect(pc.Start(cloud), 539, "same device after a failed read");
}

// Older versions drop the field when they merge. The device publishes it again.
static void OlderVersionDropsImports() {
    Cloud cloud;
    Device deck("deck", 479), pc("pc", 4);
    deck.Start(cloud);
    Json::Value app = Json::Parse(cloud.app);
    app.objVal["playtime"].objVal.erase("imported");
    cloud.app = Json::Stringify(app);
    deck.Start(cloud);
    Expect(pc.Start(cloud), 479, "import after an older version merged");
}

int main() {
    ImportReachesOtherDevice();
    OtherDevicePlaysFirst();
    OrderDoesNotMatter();
    SameMinutesAreCountedOnce();
    PlatformsAreNotAddedTogether();
    FailedCloudReadPublishesNothing();
    OlderVersionDropsImports();
    if (g_failures == 0) std::puts("imported playtime: OK");
    return g_failures == 0 ? 0 : 1;
}
