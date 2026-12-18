// Steam-start update notice: version marker parsing and comparison.
#include "flatpak_update.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace FlatpakUpdate;

static std::string Find(const std::string& s) { return FindVersion(s.data(), s.size()); }

static void TestFindVersion()
{
    using namespace std::string_literals;
    assert(Find("xx\0CloudRedirect-Version: 2.9.1+bc006d0\0yy"s) == "2.9.1+bc006d0");
    assert(Find("CloudRedirect-Version: 2.10.0-TEST1+abc1234-dirty\0"s) == "2.10.0-TEST1+abc1234-dirty");
    assert(Find("CloudRedirect-Version: \0CloudRedirect-Version: 3.0.0\0"s) == "3.0.0");
    assert(Find("CloudRedirect-Version: x1\0"s).empty());
    assert(Find("no marker here 2.9.1+abc").empty());
    assert(Find("").empty());
}

static void TestCompare()
{
    assert(CompareVersions("2.9.1", "2.9.0+bc006d0") > 0);
    assert(CompareVersions("2.10.0", "2.9.9") > 0);
    assert(CompareVersions("3.0.0", "2.99.99") > 0);
    assert(CompareVersions("2.9.0+aaa", "2.9.0+bbb-dirty") == 0);
    assert(CompareVersions("2.9.0-TEST4", "2.9.0") == 0);
    assert(CompareVersions("2.8.0", "2.9.0") < 0);
    assert(CompareVersions("0.0.0+unknown", "2.9.0") < 0);
    assert(ShortVersion("2.9.1+bc006d0") == "2.9.1");
    assert(ShortVersion("2.9.1") == "2.9.1");
}

static void TestBundledLibrary()
{
    const fs::path home = fs::temp_directory_path() / ("cr_flatpak_update_" + std::to_string(getpid()));
    fs::remove_all(home);
    const fs::path so = BundledLibraryPaths(home.string())[0];
    fs::create_directories(so.parent_path());

    assert(NewerBundledVersion("2.9.0+abc", home.string()).empty());  // no Flatpak

    // Marker past the first 1 MiB read, split across the chunk boundary.
    std::string blob((1 << 20) - 10, 'x');
    blob += std::string("CloudRedirect-Version: 2.9.1+def5678") + '\0' + "tail";
    std::ofstream(so, std::ios::binary) << blob;
    assert(ReadVersionFromFile(so.string()) == "2.9.1+def5678");

    assert(NewerBundledVersion("2.9.0+abc", home.string()) == "2.9.1+def5678");
    assert(NewerBundledVersion("2.9.1+other", home.string()).empty());
    assert(NewerBundledVersion("2.10.0+abc", home.string()).empty());
    fs::remove_all(home);
}

int main()
{
    TestFindVersion();
    TestCompare();
    TestBundledLibrary();
    printf("linux_flatpak_update_tests: OK\n");
    return 0;
}
