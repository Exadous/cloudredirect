#include "cli_setup.h"
#include "cli_setup_core.h"

#include "cloud_provider.h"
#include "cloud_provider_base.h"
#include "google_drive_provider.h"
#include "onedrive_provider.h"
#include "xdg.h"

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <netinet/in.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>

namespace CliSetup {

// ── Terminal input ──────────────────────────────────────────────────────

static termios g_savedTerminal;

static void RestoreTerminalAndDie(int sig) {
    tcsetattr(STDIN_FILENO, TCSANOW, &g_savedTerminal);
    raise(sig);  // SA_RESETHAND: the default action ends the process
}

// Turns off echo for a secret, and turns it back on even if the user presses Ctrl+C.
class HiddenInput {
public:
    HiddenInput() {
        if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &g_savedTerminal) != 0) return;
        struct sigaction action = {};
        action.sa_handler = RestoreTerminalAndDie;
        action.sa_flags = SA_RESETHAND;
        for (size_t i = 0; i < kSignalCount; ++i) sigaction(kSignals[i], &action, &m_old[i]);
        termios hidden = g_savedTerminal;
        hidden.c_lflag &= ~(tcflag_t)ECHO;
        m_active = tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden) == 0;
        m_signals = true;
    }
    ~HiddenInput() {
        if (m_active) {
            tcsetattr(STDIN_FILENO, TCSANOW, &g_savedTerminal);
            printf("\n");
        }
        if (m_signals)
            for (size_t i = 0; i < kSignalCount; ++i) sigaction(kSignals[i], &m_old[i], nullptr);
    }

private:
    static constexpr size_t kSignalCount = 4;
    static constexpr int kSignals[kSignalCount] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
    struct sigaction m_old[kSignalCount] = {};
    bool m_active = false;
    bool m_signals = false;
};

// Unbuffered, so it can be mixed with poll() on stdin. False at end of input.
static bool ReadLine(std::string& out) {
    out.clear();
    for (;;) {
        char c;
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return !out.empty();
        if (c == '\n') return true;
        out += c;
    }
}

static bool Ask(const std::string& prompt, std::string& out, bool required = true) {
    for (;;) {
        printf("%s: ", prompt.c_str());
        fflush(stdout);
        if (!ReadLine(out)) {
            printf("\nCancelled.\n");
            return false;
        }
        out = Trim(out);
        if (!out.empty() || !required) return true;
        printf("This one is needed.\n");
    }
}

static bool AskSecret(const std::string& prompt, std::string& out) {
    for (;;) {
        printf("%s (hidden while you paste or type): ", prompt.c_str());
        fflush(stdout);
        bool read;
        {
            HiddenInput hidden;
            read = ReadLine(out);
        }
        if (!read) {
            printf("\nCancelled.\n");
            return false;
        }
        out = Trim(out);
        if (!out.empty()) {
            printf("Got %zu characters.\n", out.size());
            return true;
        }
        printf("This one is needed.\n");
    }
}

// Enter (or no more input) picks the default.
static bool Confirm(const std::string& question, bool defaultYes = false) {
    for (;;) {
        std::string answer;
        printf("%s [%s]: ", question.c_str(), defaultYes ? "Y/n" : "y/N");
        fflush(stdout);
        if (!ReadLine(answer)) {
            printf("\n");
            return defaultYes;
        }
        answer = Trim(answer);
        if (answer.empty()) return defaultYes;
        if (answer == "y" || answer == "Y" || answer == "yes") return true;
        if (answer == "n" || answer == "N" || answer == "no") return false;
        printf("Answer y or n.\n");
    }
}

// ── Files ───────────────────────────────────────────────────────────────

static std::string ConfigDir() { return XdgConfigHome() + "/CloudRedirect/"; }

static std::string ReadFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

static bool WriteFileAtomic(const std::string& path, const std::string& data, mode_t mode) {
    std::string temp = path + ".tmp";
    unlink(temp.c_str());
    int fd = open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t written = 0;
    while (written < data.size()) {
        ssize_t n = write(fd, data.data() + written, data.size() - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            unlink(temp.c_str());
            return false;
        }
        written += (size_t)n;
    }
    bool ok = fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (!ok || rename(temp.c_str(), path.c_str()) != 0) {
        unlink(temp.c_str());
        return false;
    }
    return true;
}

// ── Connection check ────────────────────────────────────────────────────

// Account 0 does not exist, so this lists nothing but still proves access.
static constexpr const char* kProbePrefix = "0/";
static constexpr const char* kProbeFile = "cloudredirect-setup-test";

// Returns an empty string if the provider works.
static std::string CheckProvider(const std::string& provider, const std::string& initPath,
                                 bool testWrite) {
    auto prov = CreateCloudProvider(provider);
    if (!prov) return "unknown provider";
    if (!prov->Init(initPath)) return "the settings were not accepted";

    std::string problem;
    std::vector<std::string> folders;
    if (!prov->IsAuthenticated()) {
        problem = "not signed in";
    } else if (!prov->ListSubfoldersChecked(kProbePrefix, folders)) {
        problem = "could not list files";
    } else if (testWrite) {
        static const std::string content = "CloudRedirect setup test. Safe to delete.\n";
        if (!prov->Upload(kProbeFile, (const uint8_t*)content.data(), content.size()))
            problem = "could not write a test file (is the access read-only?)";
        else if (!prov->Remove(kProbeFile))
            problem = std::string("could not delete the test file \"") + kProbeFile + "\"";
    }
    prov->Shutdown();
    return problem;
}

// Checks credentials from a temporary file first, so a mistake never replaces
// working ones. The name has no '_', which keeps it out of the keyring.
static bool CheckCredentials(const std::string& provider, std::string& json, bool testWrite) {
    const std::string path = ConfigDir() + "setupcheck.json";
    if (!WriteFileAtomic(path, json, 0600)) {
        printf("Cannot write to %s: %s\n", ConfigDir().c_str(), strerror(errno));
        return false;
    }
    printf("Testing the connection...\n");
    std::string problem = CheckProvider(provider, path, testWrite);
    // The provider may have refreshed its tokens during the check.
    std::string updated = ReadFile(path);
    unlink(path.c_str());
    if (!updated.empty()) json = updated;

    if (problem.empty()) {
        printf("It works.\n");
        return true;
    }
    printf("The test failed: %s.\nDetails: %scloud_redirect.log\n",
           problem.c_str(), ConfigDir().c_str());
    return Confirm("Save these settings anyway?");
}

static bool SaveProvider(const std::string& provider, const std::string& credentials,
                         const std::string& folderPath) {
    const std::string configPath = ConfigDir() + "config.json";
    std::string config;
    if (!UpdateConfig(ReadFile(configPath), provider, folderPath, config)) {
        printf("%s is damaged, so it was left alone. Fix or delete it and run setup again.\n",
               configPath.c_str());
        return false;
    }

    if (!credentials.empty()) {
        // Same file names the library falls back to without explicit paths.
        const std::string path = ResolveProviderTokenPath(ConfigDir(), config, provider);
        printf("Saving. If this does not finish, look for a keyring prompt on the device's screen.\n");
        auto store = CreateTokenStore();
        if (!store || !store->Write(path, credentials)) {
            printf("Cannot save %s: %s\n", path.c_str(), strerror(errno));
            return false;
        }
        // The keyring wins over the file, so an old entry there would be used instead.
        if (store->Read(path) != credentials) {
            printf("The keyring still holds older %s credentials. Unlock it and run setup again.\n",
                   provider.c_str());
            return false;
        }
    }

    if (!WriteFileAtomic(configPath, config, 0644)) {
        printf("Cannot save %s: %s\n", configPath.c_str(), strerror(errno));
        return false;
    }
    return true;
}

// ── Key-based providers ─────────────────────────────────────────────────

static bool AskKeys(Json::Value& credentials) {
    std::string accessKey, secretKey, bucket;
    if (!Ask("Bucket name", bucket) || !Ask("Access key ID", accessKey) ||
        !AskSecret("Secret access key", secretKey))
        return false;
    credentials.objVal["bucket"] = Json::String(bucket);
    credentials.objVal["access_key_id"] = Json::String(accessKey);
    credentials.objVal["secret_access_key"] = Json::String(secretKey);
    return true;
}

static bool SetupR2() {
    printf("\nCreate an API token with Object Read & Write access in the Cloudflare\n"
           "dashboard (R2 > Manage API tokens). It shows the values asked for here.\n\n");
    Json::Value credentials = Json::Object();
    for (;;) {
        std::string input, accountId, endpoint;
        if (!Ask("Account ID, or the S3 API address", input)) return false;
        if (ParseR2Account(input, accountId, endpoint)) {
            credentials.objVal["account_id"] = Json::String(accountId);
            if (!endpoint.empty()) credentials.objVal["endpoint"] = Json::String(endpoint);
            break;
        }
        printf("That is not an R2 account ID (32 characters, 0-9 and a-f) or address.\n");
    }
    if (!AskKeys(credentials)) return false;
    std::string json = Json::Stringify(credentials);
    return CheckCredentials("r2", json, true) && SaveProvider("r2", json, {});
}

static bool SetupS3() {
    printf("\n");
    std::string endpoint, region;
    if (!Ask("Server address (for example https://s3.eu-central-003.backblazeb2.com)", endpoint) ||
        !Ask("Region (leave empty if you don't have one)", region, false))
        return false;
    if (endpoint.compare(0, 7, "http://") == 0)
        printf("Note: http:// is not encrypted. Only use it inside your own network.\n");

    Json::Value credentials = Json::Object();
    credentials.objVal["endpoint"] = Json::String(endpoint);
    if (!region.empty()) credentials.objVal["region"] = Json::String(region);
    if (!AskKeys(credentials)) return false;
    std::string json = Json::Stringify(credentials);
    return CheckCredentials("s3", json, true) && SaveProvider("s3", json, {});
}

static bool SetupFolder() {
    printf("\n");
    std::string path;
    for (;;) {
        if (!Ask("Full path of the folder", path)) return false;
        if (path == "~" || path.compare(0, 2, "~/") == 0) path = XdgHome() + path.substr(1);
        if (path[0] == '/') break;
        printf("The path has to start with / or ~.\n");
    }
    printf("Testing the folder...\n");
    std::string problem = CheckProvider("folder", path, true);
    if (!problem.empty()) {
        printf("Cannot use %s: %s.\n", path.c_str(), problem.c_str());
        return false;
    }
    printf("It works.\n");
    return SaveProvider("folder", {}, path);
}

// ── Browser sign-in ─────────────────────────────────────────────────────

struct OAuthConfig {
    const char* provider;
    const char* name;
    const char* authUrl;
    const char* tokenUrl;
    const char* scope;
    const char* clientId;
    // The redirect addresses are registered with these clients and cannot change.
    int port;
    const char* redirectUri;
    std::string (*buildCodeBody)(const std::string&, const std::string&, const std::string&);
};

static std::string RandomHex(size_t bytes) {
    std::vector<uint8_t> buffer(bytes);
    if (getentropy(buffer.data(), buffer.size()) != 0) return {};
    return crypto::ToHex(buffer.data(), buffer.size());
}

static int ListenOnLocalhost(int port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(fd, 8) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static CallbackStatus HandleBrowser(int listener, const std::string& state, std::string& code,
                                    std::string& error) {
    int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0) return CallbackStatus::NotACallback;
    timeval timeout = {3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    std::string request;
    char buffer[4096];
    while (request.size() < 65536 && request.find("\r\n\r\n") == std::string::npos) {
        ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) break;
        request.append(buffer, (size_t)n);
    }

    CallbackStatus status = CallbackStatus::NotACallback;
    size_t end = request.find(" HTTP/");
    if (request.compare(0, 4, "GET ") == 0 && end != std::string::npos)
        status = ParseCallback(request.substr(4, end - 4), state, code, error);

    const char* text = status == CallbackStatus::Ok ? "Signed in. You can close this tab and go back to the terminal."
                     : status == CallbackStatus::Denied ? "Sign-in was cancelled. Go back to the terminal."
                     : "This is not a valid sign-in. Go back to the terminal.";
    std::string response = std::string("HTTP/1.1 ") +
        (status == CallbackStatus::NotACallback ? "404 Not Found" : "200 OK") +
        "\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: " +
        std::to_string(strlen(text)) + "\r\nConnection: close\r\n\r\n" + text;
    (void)!send(fd, response.data(), response.size(), MSG_NOSIGNAL);
    close(fd);
    return status;
}

// Takes whichever comes first: the browser on this device, or a pasted address.
static bool WaitForCode(const OAuthConfig& oauth, const std::string& state, std::string& code) {
    int listener = ListenOnLocalhost(oauth.port);
    bool done = false, ok = false;
    while (!done) {
        pollfd fds[2] = {{STDIN_FILENO, POLLIN, 0}, {listener, POLLIN, 0}};
        if (poll(fds, listener >= 0 ? 2 : 1, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }

        CallbackStatus status;
        std::string error;
        bool pasted = false;
        if (listener >= 0 && (fds[1].revents & POLLIN)) {
            status = HandleBrowser(listener, state, code, error);
        } else if (fds[0].revents) {
            std::string line;
            if (!ReadLine(line)) {
                printf("\nCancelled.\n");
                break;
            }
            if (Trim(line).empty()) continue;
            pasted = true;
            status = ParseCallback(line, state, code, error);
        } else {
            continue;
        }

        switch (status) {
            case CallbackStatus::Ok:
                done = ok = true;
                break;
            case CallbackStatus::Denied:
                printf("\n%s refused the sign-in: %s\n", oauth.name, error.c_str());
                done = true;
                break;
            case CallbackStatus::WrongState:
                printf("\nThat address is from an earlier attempt. Open the link above and try again: ");
                break;
            case CallbackStatus::NotACallback:
                if (pasted)
                    printf("\nThat is not the right address. It starts with %s and contains \"code=\": ",
                           oauth.redirectUri);
                break;
        }
        fflush(stdout);
    }
    if (listener >= 0) close(listener);
    return ok;
}

static bool ExchangeCode(const OAuthConfig& oauth, const std::string& code,
                         const std::string& verifier, std::string& outTokens) {
    auto http = CreateHttpTransport("[Setup]");
    if (!http || !http->Init()) {
        printf("Networking is not available.\n");
        return false;
    }
    const std::string body = oauth.buildCodeBody(code, oauth.redirectUri, verifier);
    HttpUtil::HttpResp response;
    // Only retry when nothing was received: a code can be used once.
    for (int attempt = 0; attempt < 3 && response.status == 0; ++attempt) {
        if (attempt > 0) usleep(500 * 1000);
        response = http->RequestUrl("POST", oauth.tokenUrl, body,
                                    {"Content-Type: application/x-www-form-urlencoded"});
    }
    http->Shutdown();
    if (response.status == 0) {
        printf("Cannot reach %s. Check the internet connection.\n", oauth.name);
        return false;
    }

    Json::Value reply = Json::Parse(response.body);
    if (response.status != 200 || reply["refresh_token"].str().empty()) {
        std::string reason = reply["error_description"].str();
        if (reason.empty()) reason = reply["error"].str();
        if (reason.empty()) reason = "HTTP " + std::to_string(response.status);
        printf("%s did not accept the sign-in: %s\n", oauth.name, reason.c_str());
        return false;
    }

    int64_t lifetime = reply["expires_in"].integer();
    Json::Value tokens = Json::Object();
    tokens.objVal["access_token"] = reply["access_token"];
    tokens.objVal["refresh_token"] = reply["refresh_token"];
    tokens.objVal["expires_at"] =
        Json::Number((double)((int64_t)time(nullptr) + (lifetime > 0 ? lifetime : 3600)));
    outTokens = Json::Stringify(tokens);
    return true;
}

static bool SetupOAuth(const OAuthConfig& oauth) {
    const std::string state = RandomHex(16);
    const std::string verifier = RandomHex(32);
    if (state.empty() || verifier.empty()) {
        printf("No random numbers available from the system.\n");
        return false;
    }

    const std::string url = std::string(oauth.authUrl) + "?" + BuildQuery({
        {"client_id", oauth.clientId},
        {"redirect_uri", oauth.redirectUri},
        {"response_type", "code"},
        {"scope", oauth.scope},
        {"access_type", "offline"},
        {"prompt", "consent"},
        {"state", state},
        {"code_challenge", PkceChallenge(verifier)},
        {"code_challenge_method", "S256"},
    });

    printf("\n1. Open this link in a browser, on any device, and sign in:\n\n%s\n\n"
           "2. If the browser is on this device, setup continues by itself.\n"
           "   On another device the browser ends on a page that does not load. That is\n"
           "   expected: copy the whole address from its address bar (it starts with\n"
           "   %s) and paste it here.\n\n"
           "Address: ", url.c_str(), oauth.redirectUri);
    fflush(stdout);

    std::string code, tokens;
    if (!WaitForCode(oauth, state, code)) return false;
    printf("\nSigning in to %s...\n", oauth.name);
    return ExchangeCode(oauth, code, verifier, tokens) &&
           CheckCredentials(oauth.provider, tokens, false) &&
           SaveProvider(oauth.provider, tokens, {});
}

static bool SetupOneDrive() {
    return SetupOAuth({"onedrive", "OneDrive",
        "https://login.microsoftonline.com/common/oauth2/v2.0/authorize",
        "https://login.microsoftonline.com/common/oauth2/v2.0/token",
        OneDriveProvider::kOAuthScope, OneDriveProvider::OAuthClientId(),
        53682, "http://localhost:53682/", &OneDriveProvider::BuildAuthCodeBody});
}

static bool SetupGoogleDrive() {
    printf("\nGoogle Drive is unreliable with CloudRedirect: Google limits its shared sign-in\n"
           "to very few requests, so saves may not sync. The other providers work better.\n");
    if (!Confirm("Use Google Drive anyway?")) return false;
    return SetupOAuth({"gdrive", "Google Drive",
        "https://accounts.google.com/o/oauth2/v2/auth", "https://oauth2.googleapis.com/token",
        "https://www.googleapis.com/auth/drive.file", GoogleDriveProvider::OAuthClientId(),
        53692, "http://localhost:53692/callback", &GoogleDriveProvider::BuildAuthCodeBody});
}

// ── Playtime and achievements ───────────────────────────────────────────

static bool SetupStats() {
    const std::string configPath = ConfigDir() + "config.json";
    const std::string config = ReadFile(configPath);
    const StatsOptions current = ReadStatsOptions(config);

    printf("\nCloudRedirect can also sync these between your devices:\n");
    StatsOptions wanted;
    wanted.playtime = Confirm("Sync playtime?", current.playtime);
    wanted.achievements = Confirm("Sync achievements?", current.achievements);

    std::string updated;
    if (UpdateStatsOptions(config, wanted, updated) && WriteFileAtomic(configPath, updated, 0644))
        return true;
    printf("Cannot save the playtime and achievement settings in %s.\n", configPath.c_str());
    return false;
}

// ── Entry point ─────────────────────────────────────────────────────────

struct ProviderChoice {
    const char* id;
    const char* label;
    bool (*setup)();
};

static const ProviderChoice kProviders[] = {
    {"onedrive", "OneDrive", SetupOneDrive},
    {"r2", "Cloudflare R2", SetupR2},
    {"s3", "S3-compatible storage (Backblaze B2, Wasabi, MinIO, ...)", SetupS3},
    {"folder", "A folder on this device or a network share", SetupFolder},
    {"gdrive", "Google Drive (unreliable)", SetupGoogleDrive},
};
static constexpr size_t kProviderCount = sizeof(kProviders) / sizeof(kProviders[0]);

int Run(const std::string& provider) {
    // Change only these options, without entering the provider's keys again.
    if (provider == "stats") {
        if (Json::Parse(ReadFile(ConfigDir() + "config.json"))["provider"].str().empty()) {
            printf("No cloud provider is set up yet. Run \"cloud_redirect_cli setup\" first.\n");
            return 1;
        }
        if (!SetupStats()) return 1;
        printf("\nDone. Restart Steam to apply it.\n");
        return 0;
    }

    const ProviderChoice* choice = nullptr;
    if (provider.empty()) {
        printf("Where should CloudRedirect keep your saves?\n\n");
        for (size_t i = 0; i < kProviderCount; ++i)
            printf("  %zu. %s\n", i + 1, kProviders[i].label);
        printf("\n");
        while (!choice) {
            std::string answer;
            if (!Ask("Number", answer)) return 1;
            if (answer.size() == 1 && answer[0] >= '1' && answer[0] < (char)('1' + kProviderCount))
                choice = &kProviders[answer[0] - '1'];
            else
                printf("Enter a number from 1 to %zu.\n", kProviderCount);
        }
    } else {
        for (const auto& candidate : kProviders)
            if (provider == candidate.id) choice = &candidate;
        if (!choice) {
            fprintf(stderr, "Unknown provider: %s (use onedrive, r2, s3, folder, gdrive or stats)\n",
                    provider.c_str());
            return 1;
        }
    }

    std::error_code ec;
    std::filesystem::create_directories(ConfigDir(), ec);
    if (ec) {
        printf("Cannot create %s: %s\n", ConfigDir().c_str(), ec.message().c_str());
        return 1;
    }

    const std::string current = Json::Parse(ReadFile(ConfigDir() + "config.json"))["provider"].str();
    if (!current.empty() && current != "local" && current != choice->id) {
        printf("\nCloudRedirect uses \"%s\" now. Saves already stored there are not moved;\n"
               "\"cloud_redirect_cli migrate %s %s\" can copy them after setup.\n",
               current.c_str(), current.c_str(), choice->id);
        if (!Confirm("Switch?")) return 1;
    }

    if (!choice->setup()) {
        printf("Nothing was changed.\n");
        return 1;
    }
    const bool statsSaved = SetupStats();
    printf("\nDone. CloudRedirect now uses %s. Restart Steam to apply it.\n", choice->label);
    return statsSaved ? 0 : 1;
}

} // namespace CliSetup
