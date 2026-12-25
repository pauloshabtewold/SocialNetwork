#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::DiskManager;
using graphstore::storage::kMaxNameBytes;
using graphstore::storage::kPageHeaderSize;
using graphstore::storage::kPageSize;
using graphstore::storage::loadUsers;
using graphstore::storage::PageId;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::pageType;
using graphstore::storage::saveUsers;
using graphstore::storage::sealChecksum;
using graphstore::storage::setPageType;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::test::TempDir;

using PageBuffer = std::array<std::byte, kPageSize>;

constexpr std::size_t kDefaultCache = 64 * 4096;

std::vector<char> fileBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool startsWith(const std::string& text, const std::string& prefix) {
    return text.rfind(prefix, 0) == 0;
}

std::vector<UserRow> threeRows() {
    return {
        {0, "Ada Quill", 1990, 90210, {1, 2}},
        {1, "Bram Ostler", 1985, 10001, {0}},
        {2, "Cora Vint", 1992, 60614, {0}},
    };
}

// 300 rows with seeded names, years, zips and an undirected friend graph.
std::vector<UserRow> manyRows(std::uint32_t seed) {
    std::mt19937 rng(seed);
    const std::size_t users = 300;
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < users; ++id) {
        rows.push_back({id, "User " + std::to_string(id) + std::string(rng() % 40, 'x'),
                        1940 + rng() % 70, 10000 + rng() % 90000, {}});
    }
    for (std::uint64_t a = 0; a < users; ++a) {
        for (std::uint64_t b = a + 1; b < users; ++b) {
            if (rng() % 20 == 0) {
                rows[a].friends.push_back(b);
                rows[b].friends.push_back(a);
            }
        }
    }
    return rows;
}

// Reads page id of path, applies edit, reseals the checksum and writes it back.
void rewritePage(const std::string& path, PageId id, const std::function<void(PageBuffer&)>& edit) {
    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    PageBuffer page{};
    const Status read = disk.readPage(id, PageSpan(page));
    ASSERT_TRUE(read.ok()) << read.message();
    edit(page);
    sealChecksum(PageSpan(page));
    const Status written = disk.writePage(id, PageSpan(page));
    ASSERT_TRUE(written.ok()) << written.message();
    const Status synced = disk.sync();
    ASSERT_TRUE(synced.ok()) << synced.message();
}

// Index one past the GRAPHSTR magic in a meta page, or 0 when it is absent.
std::size_t magicEnd(const PageBuffer& page) {
    const std::string magic = "GRAPHSTR";
    for (std::size_t i = kPageHeaderSize; i + magic.size() <= kPageSize; ++i) {
        bool match = true;
        for (std::size_t j = 0; j < magic.size(); ++j) {
            if (page[i + j] != static_cast<std::byte>(magic[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return i + magic.size();
        }
    }
    return 0;
}

// Indices after the magic that hold value. The meta fields after the magic are
// little-endian, so in a store with exactly 2 users and no friendships the
// version 1, the 0x10 byte of page size 4096 and the user count 2 each appear
// exactly once.
std::vector<std::size_t> indicesAfterMagic(const PageBuffer& page, std::byte value) {
    std::vector<std::size_t> found;
    const std::size_t start = magicEnd(page);
    if (start == 0) {
        return found;
    }
    for (std::size_t i = start; i < kPageSize; ++i) {
        if (page[i] == value) {
            found.push_back(i);
        }
    }
    return found;
}

// Saves rows to path, then replaces the single meta byte holding from with to.
void saveAndPatchMeta(const std::string& path, const std::vector<UserRow>& rows, std::byte from,
                      std::byte to) {
    const Status saved = saveUsers(path, rows, kDefaultCache);
    ASSERT_TRUE(saved.ok()) << saved.message();
    bool patched = false;
    rewritePage(path, 0, [&](PageBuffer& page) {
        ASSERT_NE(magicEnd(page), 0u) << "meta page holds no GRAPHSTR magic";
        const std::vector<std::size_t> found = indicesAfterMagic(page, from);
        ASSERT_EQ(found.size(), 1u) << "meta byte to patch is not unique";
        page[found[0]] = to;
        patched = true;
    });
    ASSERT_TRUE(patched);
}

TEST(UserStore, rowsRoundTrip) {
    TempDir dir;
    const std::string path = (dir.path() / "users.gsdb").string();
    const std::vector<UserRow> rows = threeRows();

    const Status saved = saveUsers(path, rows, kDefaultCache);
    ASSERT_TRUE(saved.ok()) << saved.message();
    auto loaded = loadUsers(path, kDefaultCache);
    ASSERT_TRUE(loaded.ok()) << loaded.status().message();
    EXPECT_TRUE(loaded.value() == rows);
}

// M-003-S3-xfkd edge: user_store_test.cpp a user with 2000 friends and a name of 4028 bytes round trips and a name of 4029 bytes makes saveUsers return RecordTooLarge naming the user id and leaves a previously saved file byte-identical
TEST(UserStore, M_003_S3_xfkd_name4028RoundTripsAnd4029IsRecordTooLarge) {
    EXPECT_EQ(kMaxNameBytes, 4028u);

    TempDir dir;
    const std::string path = (dir.path() / "large.gsdb").string();

    UserRow wide{0, std::string(4028, 'n'), 1977, 94105, {}};
    for (std::uint64_t f = 1; f <= 2000; ++f) {
        wide.friends.push_back(f);
    }
    const std::vector<UserRow> fitting = {wide, {1, "Bram Ostler", 1985, 10001, {0}}};
    const Status saved = saveUsers(path, fitting, kDefaultCache);
    ASSERT_TRUE(saved.ok()) << saved.message();
    auto loaded = loadUsers(path, kDefaultCache);
    ASSERT_TRUE(loaded.ok()) << loaded.status().message();
    ASSERT_EQ(loaded.value().size(), 2u);
    EXPECT_EQ(loaded.value()[0].name.size(), 4028u);
    EXPECT_EQ(loaded.value()[0].friends.size(), 2000u);
    EXPECT_TRUE(loaded.value() == fitting);

    const std::vector<char> before = fileBytes(path);
    ASSERT_FALSE(before.empty());

    const std::vector<UserRow> tooLarge = {{0, "Ada Quill", 1990, 90210, {}},
                                           {1, std::string(4029, 'n'), 1985, 10001, {}}};
    const Status refused = saveUsers(path, tooLarge, kDefaultCache);
    EXPECT_EQ(refused.code(), StatusCode::RecordTooLarge);
    EXPECT_EQ(refused.message(),
              path + ": user 1: record of 4057 bytes exceeds the 4056-byte record limit");
    EXPECT_TRUE(fileBytes(path) == before) << "the earlier store changed";
}

// M-003-S9-xfkd error: user_store_test.cpp and network_store_test.cpp a zero-byte store file makes loadUsers return NotAGraphStoreFile and loadUsersFromStore return -1 with diag <file>: not a GraphStore file
TEST(UserStore, M_003_S9_xfkd_zeroByteFileIsNotAGraphStoreFile) {
    TempDir dir;
    const std::string path = (dir.path() / "empty.gsdb").string();
    {
        std::ofstream out(path, std::ios::binary);
        ASSERT_TRUE(out);
    }
    ASSERT_EQ(fileBytes(path).size(), 0u);

    auto loaded = loadUsers(path, kDefaultCache);
    ASSERT_FALSE(loaded.ok());
    EXPECT_EQ(loaded.status().code(), StatusCode::NotAGraphStoreFile);
    EXPECT_EQ(loaded.status().message(), path + ": not a GraphStore file");
}

// M-003-S10-xfkd error: user_store_test.cpp a checksum-valid meta page with format version 2 or with page size 8192 makes loadUsers return UnsupportedFormat naming the value
TEST(UserStore, M_003_S10_xfkd_formatVersion2OrPageSize8192IsUnsupportedFormat) {
    TempDir dir;
    const std::vector<UserRow> rows = {{0, "Ada Quill", 1990, 90210, {}},
                                       {1, "Bram Ostler", 1985, 10001, {}}};

    const std::string versionPath = (dir.path() / "v2.gsdb").string();
    saveAndPatchMeta(versionPath, rows, std::byte{0x01}, std::byte{0x02});
    auto version = loadUsers(versionPath, kDefaultCache);
    ASSERT_FALSE(version.ok()) << "rows were returned for format version 2";
    EXPECT_EQ(version.status().code(), StatusCode::UnsupportedFormat);
    EXPECT_EQ(version.status().message(), versionPath + ": unsupported format version 2");

    // 4096 little-endian is 00 10; 8192 is 00 20.
    const std::string sizePath = (dir.path() / "p8192.gsdb").string();
    saveAndPatchMeta(sizePath, rows, std::byte{0x10}, std::byte{0x20});
    auto pageSize = loadUsers(sizePath, kDefaultCache);
    ASSERT_FALSE(pageSize.ok()) << "rows were returned for page size 8192";
    EXPECT_EQ(pageSize.status().code(), StatusCode::UnsupportedFormat);
    EXPECT_TRUE(startsWith(pageSize.status().message(), sizePath + ": "))
        << pageSize.status().message();
    EXPECT_NE(pageSize.status().message().find("8192"), std::string::npos)
        << pageSize.status().message();
}

TEST(UserStore, metaUserCountMismatchIsCorruption) {
    TempDir dir;
    const std::string path = (dir.path() / "count.gsdb").string();
    const std::vector<UserRow> rows = {{0, "Ada Quill", 1990, 90210, {}},
                                       {1, "Bram Ostler", 1985, 10001, {}}};
    saveAndPatchMeta(path, rows, std::byte{0x02}, std::byte{0x03});

    auto loaded = loadUsers(path, kDefaultCache);
    ASSERT_FALSE(loaded.ok()) << "rows were returned despite a wrong user count";
    EXPECT_EQ(loaded.status().code(), StatusCode::Corruption);
    EXPECT_TRUE(startsWith(loaded.status().message(), path + ": ")) << loaded.status().message();
}

TEST(UserStore, friendRecordsPageBeforeUserRecordsPageIsCorruption) {
    TempDir dir;
    const std::string path = (dir.path() / "order.gsdb").string();
    const std::vector<UserRow> rows = {{0, "Ada Quill", 1990, 90210, {1}},
                                       {1, "Bram Ostler", 1985, 10001, {0}}};
    const Status saved = saveUsers(path, rows, kDefaultCache);
    ASSERT_TRUE(saved.ok()) << saved.message();
    {
        auto opened = DiskManager::openReadOnly(path);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        ASSERT_EQ(opened.value().pageCount(), 3u) << "expected meta, one user page, one friend page";
    }

    rewritePage(path, 1, [](PageBuffer& page) {
        ASSERT_EQ(pageType(page), PageType::UserRecords);
        setPageType(PageSpan(page), PageType::FriendRecords);
    });
    rewritePage(path, 2, [](PageBuffer& page) {
        ASSERT_EQ(pageType(page), PageType::FriendRecords);
        setPageType(PageSpan(page), PageType::UserRecords);
    });

    auto loaded = loadUsers(path, kDefaultCache);
    ASSERT_FALSE(loaded.ok()) << "rows were returned from misordered pages";
    EXPECT_EQ(loaded.status().code(), StatusCode::Corruption);
    EXPECT_TRUE(startsWith(loaded.status().message(), path + ": page "))
        << loaded.status().message();
}

TEST(UserStore, storeSavedWithOnePageCacheEqualsDefaultCache) {
    TempDir dir;
    const std::vector<UserRow> rows = manyRows(20261225u);
    const std::string small = (dir.path() / "small-cache.gsdb").string();
    const std::string large = (dir.path() / "default-cache.gsdb").string();

    const Status savedSmall = saveUsers(small, rows, 4096);
    ASSERT_TRUE(savedSmall.ok()) << savedSmall.message();
    const Status savedLarge = saveUsers(large, rows, kDefaultCache);
    ASSERT_TRUE(savedLarge.ok()) << savedLarge.message();

    auto loadedSmall = loadUsers(small, 4096);
    ASSERT_TRUE(loadedSmall.ok()) << loadedSmall.status().message();
    auto loadedLarge = loadUsers(large, kDefaultCache);
    ASSERT_TRUE(loadedLarge.ok()) << loadedLarge.status().message();
    EXPECT_TRUE(loadedSmall.value() == rows);
    EXPECT_TRUE(loadedLarge.value() == rows);
}

}  // namespace
