#include "unpushed_batch.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

namespace UB = UnpushedBatch;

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

CloudIntercept::UploadFileMeta Meta(uint8_t shaByte, uint64_t size, uint64_t ts) {
    CloudIntercept::UploadFileMeta m;
    m.sha.assign(20, shaByte);
    m.size = size;
    m.timestamp = ts;
    return m;
}

void TestNoRecord() {
    const uint32_t appId = 1;
    CHECK(!UB::Exists(kAccount, appId));
    CHECK(!UB::Load(kAccount, appId).has_value());
}

// Values that do not fit a double (CN, build ID, timestamp) survive intact.
void TestRoundTrip() {
    const uint32_t appId = 2;
    UB::Record r;
    r.cn = 0x1234567890ABCDEFull;
    r.buildId = 0xFEDCBA0987654321ull;
    r.uploads["user1.dat"] = Meta(0xAB, 120562, 0x1FFFFFFFFFFFFFull);
    r.uploads["dir/\xc3\xa4\xc3\xb6.sav"] = Meta(0x01, 7, 42);
    r.platforms["user1.dat"] = 0xFFFFFFFFu;
    r.deletes.insert("old.sav");
    CHECK(UB::Save(kAccount, appId, r));
    CHECK(UB::Exists(kAccount, appId));

    auto loaded = UB::Load(kAccount, appId);
    CHECK(loaded.has_value());
    if (!loaded) return;
    CHECK(loaded->cn == r.cn);
    CHECK(loaded->buildId == r.buildId);
    CHECK(loaded->uploads.size() == 2);
    CHECK(loaded->uploads["user1.dat"].sha == r.uploads["user1.dat"].sha);
    CHECK(loaded->uploads["user1.dat"].size == 120562);
    CHECK(loaded->uploads["user1.dat"].timestamp == 0x1FFFFFFFFFFFFFull);
    CHECK(loaded->uploads["dir/\xc3\xa4\xc3\xb6.sav"].sha == r.uploads["dir/\xc3\xa4\xc3\xb6.sav"].sha);
    CHECK(loaded->platforms.size() == 1);
    CHECK(loaded->platforms["user1.dat"] == 0xFFFFFFFFu);
    CHECK(loaded->deletes.size() == 1 && loaded->deletes.count("old.sav") == 1);
}

void TestNoBuildId() {
    const uint32_t appId = 3;
    UB::Record r;
    r.cn = 5;
    CHECK(UB::Save(kAccount, appId, r));
    auto loaded = UB::Load(kAccount, appId);
    CHECK(loaded.has_value() && !loaded->buildId.has_value());
}

// A slower retry finishing must not clear a newer failed batch.
void TestClearIfAtMost() {
    const uint32_t appId = 4;
    UB::Record r;
    r.cn = 12;
    r.uploads["a"] = Meta(1, 1, 1);
    CHECK(UB::Save(kAccount, appId, r));

    UB::ClearIfAtMost(kAccount, appId, 11);
    CHECK(UB::Exists(kAccount, appId));
    UB::ClearIfAtMost(kAccount, appId, 12);
    CHECK(!UB::Exists(kAccount, appId));
    UB::ClearIfAtMost(kAccount, appId, 99);   // no record: no-op
    CHECK(!UB::Exists(kAccount, appId));
}

void TestMerge() {
    UB::Record older;
    older.cn = 11;
    older.buildId = 100;
    older.uploads["keep"] = Meta(1, 1, 1);
    older.uploads["replaced"] = Meta(2, 2, 2);
    older.uploads["deleted-later"] = Meta(3, 3, 3);
    older.platforms["replaced"] = 7;
    older.platforms["deleted-later"] = 7;
    older.deletes.insert("reuploaded-later");

    UB::Record newer;
    newer.cn = 12;
    newer.uploads["replaced"] = Meta(9, 9, 9);
    newer.uploads["reuploaded-later"] = Meta(8, 8, 8);
    newer.deletes.insert("deleted-later");

    auto m = UB::Merge(older, newer);
    CHECK(m.cn == 12);
    CHECK(m.buildId == 100u);            // newer had none: keep older's
    CHECK(m.uploads.size() == 3);
    CHECK(m.uploads["keep"].sha == Meta(1, 1, 1).sha);
    CHECK(m.uploads["replaced"].sha == Meta(9, 9, 9).sha);
    CHECK(m.platforms.count("replaced") == 0);   // newer upload carries no platforms
    CHECK(m.uploads.count("deleted-later") == 0);
    CHECK(m.platforms.count("deleted-later") == 0);
    CHECK(m.deletes.count("deleted-later") == 1);
    CHECK(m.uploads.count("reuploaded-later") == 1);
    CHECK(m.deletes.count("reuploaded-later") == 0);

    // A lower CN merged on top never lowers the record's CN.
    UB::Record stale;
    stale.cn = 3;
    stale.buildId = 200;
    auto m2 = UB::Merge(m, stale);
    CHECK(m2.cn == 12);
    CHECK(m2.buildId == 200u);
}

void TestSaveMerged() {
    const uint32_t appId = 5;
    UB::Record first;
    first.cn = 20;
    first.uploads["a"] = Meta(1, 1, 1);
    CHECK(UB::SaveMerged(kAccount, appId, first));

    UB::Record second;
    second.cn = 21;
    second.uploads["b"] = Meta(2, 2, 2);
    CHECK(UB::SaveMerged(kAccount, appId, second));

    auto loaded = UB::Load(kAccount, appId);
    CHECK(loaded.has_value());
    if (!loaded) return;
    CHECK(loaded->cn == 21);
    CHECK(loaded->uploads.size() == 2);
}

void TestCorruptRecordIgnored() {
    const uint32_t appId = 6;
    UB::Record r;
    r.cn = 1;
    CHECK(UB::Save(kAccount, appId, r));
    auto path = std::filesystem::temp_directory_path() / "cr_unpushed_batch_tests" /
                std::to_string(kAccount) / std::to_string(appId) /
                "unpushed_batch.cloudredirect";
    {
        FILE* f = std::fopen(path.string().c_str(), "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fputs("{not json", f);
            std::fclose(f);
        }
    }
    CHECK(!UB::Load(kAccount, appId).has_value());
}

} // namespace

int main() {
    auto root = std::filesystem::temp_directory_path() / "cr_unpushed_batch_tests";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    UB::Init(root.string());

    TestNoRecord();
    TestRoundTrip();
    TestNoBuildId();
    TestClearIfAtMost();
    TestMerge();
    TestSaveMerged();
    TestCorruptRecordIgnored();

    std::filesystem::remove_all(root, ec);

    if (g_failures == 0) {
        std::printf("unpushed_batch_tests: all tests passed\n");
        return 0;
    }
    std::printf("unpushed_batch_tests: %d failure(s)\n", g_failures);
    return 1;
}
