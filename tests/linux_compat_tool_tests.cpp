// Proton detection for AutoCloud roots: compat.vdf platform overrides first,
// then the app's compatibility tool in config.vdf (CompatToolMapping).
#include "autocloud_scan.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

static fs::path g_steam;

static bool RunsAsWindows(uint32_t appId) {
    const auto dirs = AutoCloudScan::GetRootTokenDirectories(g_steam.string(), appId, 42);
    const std::string prefix = (g_steam / "steamapps/compatdata" / std::to_string(appId) / "pfx").string();
    const bool inPrefix = dirs.at("%WinAppDataLocalLow%").rfind(prefix, 0) == 0;
    // Proton apps never advertise native Linux roots.
    assert(inPrefix == !dirs.count("%LinuxHome%"));
    return inPrefix;
}

int main() {
    auto pattern = (fs::temp_directory_path() / "cloudredirect-compat-XXXXXX").string();
    const char* fixture = mkdtemp(pattern.data());
    assert(fixture);
    const fs::path root(fixture);
    g_steam = root / "Steam";
    setenv("HOME", (root / "home").c_str(), 1);
    fs::create_directories(g_steam / "config");
    fs::create_directories(g_steam / "userdata/42/config");
    for (int app : {301, 302, 303, 304, 305, 306, 307})
        fs::create_directories(g_steam / "steamapps/compatdata" / std::to_string(app) / "pfx");

    // 307 has both an override and a Linux tool; the override wins, as in Steam.
    std::ofstream(g_steam / "userdata/42/config/compat.vdf")
        << "\"platform_overrides\"\n{\n"
           "\t\"301\"\n\t{\n\t\t\"dest\"\t\t\"linux\"\n\t\t\"src\"\t\t\"windows\"\n\t}\n"
           "\t\"307\"\n\t{\n\t\t\"dest\"\t\t\"linux\"\n\t\t\"src\"\t\t\"windows\"\n\t}\n}\n";
    // Key case differs between installs ("Valve"/"valve"); lookups ignore it.
    std::ofstream(g_steam / "config/config.vdf")
        << "\"InstallConfigStore\"\n{\n\t\"Software\"\n\t{\n\t\t\"valve\"\n\t\t{\n\t\t\t\"Steam\"\n\t\t\t{\n"
           "\t\t\t\t\"CompatToolMapping\"\n\t\t\t\t{\n"
           "\t\t\t\t\t\"0\"\n\t\t\t\t\t{\n\t\t\t\t\t\t\"name\"\t\t\"proton_9\"\n\t\t\t\t\t}\n"
           "\t\t\t\t\t\"302\"\n\t\t\t\t\t{\n\t\t\t\t\t\t\"name\"\t\t\"proton-stable\"\n"
           "\t\t\t\t\t\t\"config\"\t\t\"\"\n\t\t\t\t\t\t\"priority\"\t\t\"250\"\n\t\t\t\t\t}\n"
           "\t\t\t\t\t\"303\"\n\t\t\t\t\t{\n\t\t\t\t\t\t\"name\"\t\t\"GE-Proton9-20\"\n\t\t\t\t\t}\n"
           "\t\t\t\t\t\"304\"\n\t\t\t\t\t{\n\t\t\t\t\t\t\"name\"\t\t\"steamlinuxruntime_sniper\"\n\t\t\t\t\t}\n"
           "\t\t\t\t\t\"305\"\n\t\t\t\t\t{\n\t\t\t\t\t\t\"name\"\t\t\"\"\n\t\t\t\t\t}\n"
           "\t\t\t\t\t\"307\"\n\t\t\t\t\t{\n\t\t\t\t\t\t\"name\"\t\t\"steamlinuxruntime\"\n\t\t\t\t\t}\n"
           "\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n";
    assert(RunsAsWindows(301));   // compat.vdf platform override
    assert(RunsAsWindows(302));   // per-app Proton (distribution alias)
    assert(RunsAsWindows(303));   // per-app custom Proton build, mixed case
    assert(!RunsAsWindows(304));  // per-app Steam Linux Runtime = Linux version
    assert(!RunsAsWindows(305));  // empty tool name = no choice; compat.vdf decides
    assert(!RunsAsWindows(306));  // the global "0" default alone does not count
    assert(RunsAsWindows(307));   // compat.vdf override beats a Linux tool
    fs::remove_all(root);
    return 0;
}
