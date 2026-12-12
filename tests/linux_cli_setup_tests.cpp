// "cloud_redirect_cli setup": parsing rules, and a full run with the folder provider.
#include "cli_setup_core.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace CliSetup;

static void TestCallback() {
    std::string code, error;
    auto parse = [&](const std::string& s) { return ParseCallback(s, "st1", code, error); };

    assert(parse("http://localhost:53692/callback?state=st1&code=4%2F0Abc-d_e&scope=x\n") == CallbackStatus::Ok);
    assert(code == "4/0Abc-d_e");
    assert(parse("/?code=M.C5_BAY&state=st1") == CallbackStatus::Ok && code == "M.C5_BAY");
    assert(parse("  code=abc&state=st1#frag ") == CallbackStatus::Ok && code == "abc");

    // A code from another sign-in must never be accepted.
    assert(parse("/?code=abc&state=other") == CallbackStatus::WrongState && code.empty());
    assert(parse("/?code=abc") == CallbackStatus::WrongState && code.empty());
    assert(parse("/?error=access_denied&state=st1") == CallbackStatus::Denied && error == "access_denied");
    assert(parse("/favicon.ico") == CallbackStatus::NotACallback);
    assert(parse("") == CallbackStatus::NotACallback);
}

static void TestOAuthRequest() {
    // RFC 7636, appendix B.
    assert(PkceChallenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk") ==
           "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
    assert(BuildQuery({{"a", "x y"}, {"b", "http://l:1/"}}) == "a=x%20y&b=http%3A%2F%2Fl%3A1%2F");
}

static void TestR2Account() {
    const std::string id = "0123456789abcdef0123456789ABCDEF";
    std::string account, endpoint;
    assert(ParseR2Account(" " + id + " ", account, endpoint) && account == id && endpoint.empty());
    assert(ParseR2Account("https://" + id + ".r2.cloudflarestorage.com/bucket", account, endpoint));
    assert(account == id && endpoint.empty());
    assert(ParseR2Account(id + ".eu.r2.cloudflarestorage.com", account, endpoint));
    assert(account == id && endpoint == "https://" + id + ".eu.r2.cloudflarestorage.com");
    assert(!ParseR2Account("https://" + id + ".example.com", account, endpoint));
    assert(!ParseR2Account(id + "0", account, endpoint));
    assert(!ParseR2Account("", account, endpoint));
}

static void TestConfig() {
    std::string out;
    assert(UpdateConfig("", "r2", "", out));
    assert(Json::Parse(out)["provider"].str() == "r2");

    // A config copied from another PC carries that PC's paths.
    assert(UpdateConfig(R"({"provider":"gdrive","token_path":"/home/a/t.json","sync_playtime":false,
        "upload_inflight_mb":32,"token_paths":{"r2":"/home/a/r2.json","gdrive":"/home/a/g.json"}})",
        "r2", "", out));
    Json::Value config = Json::Parse(out);
    assert(config["provider"].str() == "r2");
    assert(!config.has("token_path") && !config["token_paths"].has("r2"));
    assert(config["token_paths"]["gdrive"].str() == "/home/a/g.json");
    assert(config["sync_playtime"].type == Json::Type::Bool && !config["sync_playtime"].boolean());
    assert(config["upload_inflight_mb"].integer() == 32);

    assert(UpdateConfig("{}", "folder", "/mnt/nas", out));
    assert(Json::Parse(out)["sync_path"].str() == "/mnt/nas");
    assert(!UpdateConfig("not json", "r2", "", out));
}

static void TestStats() {
    auto on = [](const std::string& json) {
        StatsOptions o = ReadStatsOptions(json);
        return (o.playtime ? 1 : 0) + (o.achievements ? 2 : 0);
    };
    // The same result the library reaches.
    assert(on("{}") == 0);
    assert(on(R"({"sync_playtime":true})") == 1);
    assert(on(R"({"stats_sync_enabled":true,"sync_playtime":true,"sync_achievements":true})") == 3);
    assert(on(R"({"stats_sync_enabled":false,"sync_playtime":true,"sync_achievements":true})") == 0);

    std::string out;
    assert(UpdateStatsOptions(R"({"provider":"r2","stats_sync_enabled":false})", {true, false}, out));
    assert(on(out) == 1 && Json::Parse(out)["provider"].str() == "r2");
    assert(UpdateStatsOptions(out, {false, false}, out) && on(out) == 0);
    assert(!UpdateStatsOptions("damaged", {true, true}, out));
}

static int RunSetup(const std::string& cli, const std::string& arguments, const std::string& input) {
    FILE* pipe = popen(("'" + cli + "' setup " + arguments + " > /dev/null 2>&1").c_str(), "w");
    assert(pipe);
    fwrite(input.data(), 1, input.size(), pipe);
    return pclose(pipe);
}

static std::string ReadAll(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

static void TestFolderRun(const std::string& cli) {
    char root[] = "/tmp/cr-setup-XXXXXX";
    assert(mkdtemp(root));
    const fs::path config = fs::path(root) / "CloudRedirect" / "config.json";
    const std::string saves = std::string(root) + "/my saves";
    setenv("XDG_CONFIG_HOME", root, 1);

    assert(RunSetup(cli, "stats", "y\ny\n") != 0 && !fs::exists(config));  // no provider yet
    assert(RunSetup(cli, "", "9\n4\nrelative\n" + saves + "\nmaybe\ny\nn\n") == 0);
    Json::Value written = Json::Parse(ReadAll(config));
    assert(written["provider"].str() == "folder" && written["sync_path"].str() == saves);
    assert(fs::is_directory(saves) && fs::is_empty(saves));  // test file removed
    assert(written["sync_playtime"].boolean() && !written["sync_achievements"].boolean());

    // Enter keeps the current answers.
    assert(RunSetup(cli, "folder", saves + "\n\n\n") == 0);
    assert(Json::DeepEqual(Json::Parse(ReadAll(config)), written));
    assert(RunSetup(cli, "stats", "n\ny\n") == 0);
    const Json::Value changed = Json::Parse(ReadAll(config));
    assert(!changed["sync_playtime"].boolean() && changed["sync_achievements"].boolean());
    assert(changed["provider"].str() == "folder" && changed["sync_path"].str() == saves);

    // Cancelling, an unknown provider and a damaged config all leave the file alone.
    const std::string before = ReadAll(config);
    assert(RunSetup(cli, "r2", "n\n") != 0 && ReadAll(config) == before);
    assert(RunSetup(cli, "r2", "y\n") != 0 && ReadAll(config) == before);
    assert(RunSetup(cli, "dropbox", "") != 0 && ReadAll(config) == before);
    std::ofstream(config, std::ios::trunc) << "damaged";
    assert(RunSetup(cli, "folder", saves + "\n") != 0 && ReadAll(config) == "damaged");

    fs::remove_all(root);
}

int main(int argc, char** argv) {
    TestCallback();
    TestOAuthRequest();
    TestR2Account();
    TestConfig();
    TestStats();
    assert(argc == 2);
    TestFolderRun(argv[1]);
    puts("cli setup tests passed");
    return 0;
}
