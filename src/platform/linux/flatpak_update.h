#pragma once
// Tells Steam-start notifications when the installed CloudRedirect Flatpak
// carries a newer library than the one Steam loaded. The Flatpak updates on
// its own; the library in ~/.local/share/CloudRedirect only changes when the
// app installs it, so the user is pointed at the app.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace FlatpakUpdate {

// Every library carries this marker followed by its version string, so the
// version of another copy can be read without loading it.
#define CR_VERSION_MARKER "CloudRedirect-Version: "
inline constexpr char kVersionMarker[] = CR_VERSION_MARKER;

// Version text after the marker, up to the first character that cannot be
// part of a version ("2.9.1+bc006d0", "2.10.0-TEST1+abc1234-dirty").
inline std::string FindVersion(const char* data, size_t size)
{
    const size_t mlen = sizeof(kVersionMarker) - 1;
    for (size_t i = 0; i + mlen < size; ++i) {
        if (data[i] != kVersionMarker[0] || memcmp(data + i, kVersionMarker, mlen) != 0)
            continue;
        size_t j = i + mlen;
        std::string v;
        while (j < size && v.size() < 64) {
            const char c = data[j];
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                c == '.' || c == '+' || c == '-')
                v.push_back(c);
            else
                break;
            ++j;
        }
        if (!v.empty() && v[0] >= '0' && v[0] <= '9')
            return v;
    }
    return {};
}

inline std::string ReadVersionFromFile(const std::string& path)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return {};
    std::vector<char> buf(1 << 20);
    std::string carry;
    std::string found;
    size_t n;
    while (found.empty() && (n = fread(buf.data(), 1, buf.size(), f)) > 0) {
        // Keep the tail of the previous chunk so a marker split across reads
        // is still found.
        std::string chunk = carry;
        chunk.append(buf.data(), n);
        found = FindVersion(chunk.data(), chunk.size());
        const size_t keep = sizeof(kVersionMarker) + 64;
        carry = chunk.size() > keep ? chunk.substr(chunk.size() - keep) : chunk;
    }
    fclose(f);
    return found;
}

// Compares major.minor.patch only; prerelease and build parts are ignored so a
// rebuild of the same version never counts as an update.
inline int CompareVersions(const std::string& a, const std::string& b)
{
    auto parse = [](const std::string& v, int out[3]) {
        out[0] = out[1] = out[2] = 0;
        size_t pos = 0;
        for (int k = 0; k < 3 && pos < v.size(); ++k) {
            if (v[pos] < '0' || v[pos] > '9') break;
            out[k] = atoi(v.c_str() + pos);
            while (pos < v.size() && v[pos] >= '0' && v[pos] <= '9') ++pos;
            if (pos >= v.size() || v[pos] != '.') break;
            ++pos;
        }
    };
    int x[3], y[3];
    parse(a, x);
    parse(b, y);
    for (int k = 0; k < 3; ++k) {
        if (x[k] != y[k]) return x[k] < y[k] ? -1 : 1;
    }
    return 0;
}

// Library shipped inside the installed Flatpak (per-user and system installs).
inline std::vector<std::string> BundledLibraryPaths(const std::string& dataHome)
{
    const char* rel = "/app/org.cloudredirect.CloudRedirect/current/active/files/share/cloud_redirect/cloud_redirect.so";
    return { dataHome + "/flatpak" + rel, std::string("/var/lib/flatpak") + rel };
}

// Newest Flatpak library version that is newer than `loaded`, or empty.
inline std::string NewerBundledVersion(const std::string& loaded, const std::string& dataHome)
{
    std::string best;
    for (const std::string& path : BundledLibraryPaths(dataHome)) {
        const std::string v = ReadVersionFromFile(path);
        if (v.empty() || CompareVersions(v, loaded) <= 0)
            continue;
        if (best.empty() || CompareVersions(v, best) > 0)
            best = v;
    }
    return best;
}

// "2.9.1+bc006d0" -> "2.9.1" for messages.
inline std::string ShortVersion(const std::string& v)
{
    const size_t cut = v.find_first_of("+");
    return cut == std::string::npos ? v : v.substr(0, cut);
}

} // namespace FlatpakUpdate
