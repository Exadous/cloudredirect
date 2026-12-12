// Steam keeps the time_stamp it sends with an upload as the file's remote time.
// A change list that later reports another time for the same file makes Steam
// treat it as changed elsewhere, so the next local change becomes a conflict.
//
// Drives the request handlers the way Steam does, against a folder provider:
//   1. this device uploads user1
//   2. another device uploads user2
//   3. the launch change list is a delta without user1, so Steam keeps its own time
//   4. the exit change list is complete, and user1 must still carry that time
#include "app_state.h"
#include "cloud_intercept.h"
#include "cloud_storage.h"
#include "http_server.h"
#include "local_disk_provider.h"
#include "local_metadata_store.h"
#include "local_storage.h"
#include "pending_ops_journal.h"
#include "rpc_handlers.h"
#include "unpushed_batch.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace CloudIntercept;

static int g_failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            ++g_failures;                                                  \
        }                                                                  \
    } while (0)

namespace {

constexpr uint32_t kAccount = 4242;
constexpr uint32_t kApp = 367520;
constexpr uint64_t kUser1Time = 1600000000;   // far from the time of the test run
constexpr uint64_t kUser2Time = 1600050000;
const std::string kRoot = "%WinAppDataLocalLow%";
const std::string kUser1 = "Studio/Game/user1.dat";
const std::string kUser2 = "Studio/Game/user2.dat";

std::vector<PB::Field> Fields(const std::vector<uint8_t>& bytes) {
    return PB::Parse(bytes.data(), bytes.size());
}

// PUT to the address BeginFileUpload answered with, as Steam does.
bool Put(const std::string& path, const std::string& content) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(HttpServer::GetPort());
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bool ok = false;
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        std::string request = "PUT " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: " +
            std::to_string(content.size()) + "\r\nConnection: close\r\n\r\n" + content;
        if (send(fd, request.data(), request.size(), 0) == static_cast<ssize_t>(request.size())) {
            char reply[256] = {};
            ssize_t n = recv(fd, reply, sizeof(reply) - 1, 0);
            ok = n > 0 && std::string(reply).find(" 200") != std::string::npos;
        }
    }
    close(fd);
    return ok;
}

// One upload batch with a single file. Returns the change number Steam records.
uint64_t Upload(const std::string& name, const std::string& content, uint64_t timeStamp) {
    const std::string remoteName = kRoot + name;

    PB::Writer begin;
    begin.WriteVarint(1, kApp);
    begin.WriteString(3, remoteName);
    const RpcResult batch = HandleBeginBatch(kApp, Fields(begin.Data()));
    const auto batchFields = Fields(batch.body.Data());
    const auto* batchId = PB::FindField(batchFields, 1);
    const auto* batchCn = PB::FindField(batchFields, 4);
    CHECK(batch.eresult == kEResultOK && batchId && batchCn);
    if (!batchId || !batchCn) return 0;

    PB::Writer file;
    file.WriteVarint(1, kApp);
    file.WriteVarint(2, content.size());
    file.WriteVarint(3, content.size());
    if (timeStamp != 0) file.WriteVarint(5, timeStamp);
    file.WriteString(6, remoteName);
    const RpcResult upload = HandleBeginFileUpload(kApp, Fields(file.Data()));
    const auto uploadFields = Fields(upload.body.Data());
    const auto* block = PB::FindField(uploadFields, 2);
    CHECK(block != nullptr);
    if (!block) return 0;
    const auto blockFields = PB::Parse(block->data, block->dataLen);
    CHECK(Put(std::string(PB::GetString(blockFields, 2)), content));

    PB::Writer commit;
    commit.WriteVarint(1, 1);
    commit.WriteVarint(2, kApp);
    commit.WriteString(4, remoteName);
    const RpcResult committed = HandleCommitFileUpload(kApp, Fields(commit.Data()));
    const auto committedFields = Fields(committed.body.Data());
    const auto* ok = PB::FindField(committedFields, 1);
    CHECK(ok && ok->varintVal == 1);

    PB::Writer complete;
    complete.WriteVarint(1, kApp);
    complete.WriteVarint(2, batchId->varintVal);
    complete.WriteVarint(3, 1);
    CHECK(HandleCompleteBatch(kApp, Fields(complete.Data())).eresult == kEResultOK);
    CloudStorage::WaitForPendingPublish(kAccount, kApp);
    return batchCn->varintVal;
}

struct ChangeList {
    uint64_t cn = 0;
    bool delta = false;
    std::map<std::string, uint64_t> times;   // file name without its folder -> time_stamp
};

ChangeList GetChangeList(uint64_t clientCn) {
    PB::Writer request;
    request.WriteVarint(1, kApp);
    request.WriteVarint(2, clientCn);
    const RpcResult result = HandleGetChangelist(kApp, Fields(request.Data()));
    ChangeList list;
    for (const auto& field : Fields(result.body.Data())) {
        if (field.fieldNum == 1) list.cn = field.varintVal;
        if (field.fieldNum == 3) list.delta = field.varintVal != 0;
        if (field.fieldNum != 2) continue;
        const auto file = PB::Parse(field.data, field.dataLen);
        const auto* time = PB::FindField(file, 3);
        list.times[std::string(PB::GetString(file, 1))] = time ? time->varintVal : 0;
    }
    return list;
}

// What a second device leaves in the cloud: a new file and the next change number.
void UploadFromOtherDevice(const fs::path& cloud, const std::string& name,
                           const std::string& content, uint64_t timeStamp) {
    auto fetched = CloudStorage::FetchCloudState(kAccount, kApp);
    CHECK(fetched.status == CloudStorage::StateFetchStatus::Ok);
    CloudStorage::FileEntry entry;
    entry.sha = LocalStorage::SHA1(reinterpret_cast<const uint8_t*>(content.data()), content.size());
    entry.timestamp = timeStamp;
    entry.size = content.size();
    std::string hex;
    for (uint8_t byte : entry.sha) {
        char digits[3];
        std::snprintf(digits, sizeof(digits), "%02x", byte);
        hex += digits;
    }
    const fs::path app = cloud / std::to_string(kAccount) / std::to_string(kApp);
    fs::create_directories(app / "blobs" / name);
    std::ofstream(app / "blobs" / name / hex, std::ios::binary) << content;
    fetched.state.files[name] = entry;
    ++fetched.state.cn;
    std::ofstream(app / "state.cloudredirect", std::ios::binary)
        << CloudStorage::SerializeState(fetched.state);
    std::ofstream(app / "cn.cloudredirect", std::ios::binary) << fetched.state.cn;
}

void TestOwnUploadKeepsItsTime(const fs::path& cloud) {
    const uint64_t cn = Upload(kUser1, "first save", kUser1Time);
    CHECK(cn == 1);

    // Built from the local copy when the cloud cannot be reached.
    const auto local = LocalStorage::GetFileEntry(kAccount, kApp, kUser1);
    CHECK(local && local->timestamp == kUser1Time);

    UploadFromOtherDevice(cloud, kUser2, "save from another device", kUser2Time);

    const ChangeList launch = GetChangeList(cn);
    CHECK(launch.cn == cn + 1);
    CHECK(launch.delta);
    CHECK(launch.times.count("user1.dat") == 0);
    CHECK(launch.times.count("user2.dat") == 1 && launch.times.at("user2.dat") == kUser2Time);

    const ChangeList exit = GetChangeList(launch.cn);
    CHECK(exit.cn == launch.cn);
    CHECK(!exit.delta);
    CHECK(exit.times.count("user1.dat") == 1 && exit.times.at("user1.dat") == kUser1Time);
    CHECK(exit.times.count("user2.dat") == 1 && exit.times.at("user2.dat") == kUser2Time);
}

// A request without a time_stamp still gets a usable time.
void TestUploadWithoutTime() {
    const uint64_t cn = Upload(kUser1, "second save", 0);
    const ChangeList list = GetChangeList(cn);
    CHECK(list.times.count("user1.dat") == 1 && list.times.at("user1.dat") > kUser2Time);
}

} // namespace

int main() {
    char pattern[] = "/tmp/cr-upload-time-XXXXXX";
    const char* made = mkdtemp(pattern);
    if (!made) {
        std::printf("FAIL: no temporary folder\n");
        return 1;
    }
    const fs::path base = made;
    const fs::path cloud = base / "cloud";
    const std::string root = (base / "CloudRedirect").string() + "/";
    fs::create_directories(cloud);
    fs::create_directories(root + "storage");
    fs::create_directories(base / "Steam");
    setenv("HOME", base.c_str(), 1);
    setenv("XDG_CONFIG_HOME", (base / "config").c_str(), 1);

    SetSteamPath((base / "Steam").string());
    SetAccountId(kAccount);
    auto provider = std::make_unique<LocalDiskProvider>();
    CHECK(provider->Init(cloud.string()));
    CloudStorage::Init(root, std::move(provider));
    LocalStorage::Init(root + "storage");
    LocalMetadataStore::Init(root + "storage");
    PendingOpsJournal::Init(root + "storage");
    UnpushedBatch::Init(root + "storage");
    CHECK(HttpServer::Start(root + "storage", kAccount));
    LocalStorage::InitApp(kAccount, kApp);

    TestOwnUploadKeepsItsTime(cloud);
    TestUploadWithoutTime();

    HttpServer::Stop();
    CloudStorage::Shutdown();
    std::error_code ec;
    fs::remove_all(base, ec);

    if (g_failures == 0) std::printf("linux_upload_timestamp_tests: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
