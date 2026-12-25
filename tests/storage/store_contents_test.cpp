#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "storage/buffer_pool.h"
#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/slotted_page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::BufferPool;
using graphstore::storage::DiskManager;
using graphstore::storage::encodeFriendRecord;
using graphstore::storage::encodeUserRecord;
using graphstore::storage::kPageSize;
using graphstore::storage::loadUsers;
using graphstore::storage::PageId;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::pageType;
using graphstore::storage::putU32;
using graphstore::storage::putU64;
using graphstore::storage::readStoreContents;
using graphstore::storage::saveUsers;
using graphstore::storage::SlottedPage;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::storage::WriteAheadLog;
using graphstore::test::TempDir;

using PageBuffer = std::array<std::byte, kPageSize>;
using Bytes = std::vector<std::byte>;

constexpr std::size_t kDefaultCache = 64 * 4096;

// 50 rows with names long enough to need several user pages, and a seeded
// undirected friend graph.
std::vector<UserRow> fiftyRows() {
    std::mt19937 rng(707);
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < 50; ++id) {
        rows.push_back({id, "Member " + std::to_string(id) + std::string(150 + rng() % 200, 'm'),
                        1950 + rng() % 60, 20000 + rng() % 70000, {}});
    }
    for (std::uint64_t a = 0; a < 50; ++a) {
        for (std::uint64_t b = a + 1; b < 50; ++b) {
            if (rng() % 3 == 0) {
                rows[a].friends.push_back(b);
                rows[b].friends.push_back(a);
            }
        }
    }
    return rows;
}

// The user record layout of user_store.h, written out by hand: id u64,
// birth year u64, zip u64, name length u32, then the name bytes.
Bytes expectedUserRecord(const UserRow& row) {
    Bytes bytes(28 + row.name.size());
    putU64(bytes, 0, row.id);
    putU64(bytes, 8, row.birthYear);
    putU64(bytes, 16, row.zip);
    putU32(bytes, 24, static_cast<std::uint32_t>(row.name.size()));
    for (std::size_t i = 0; i < row.name.size(); ++i) {
        bytes[28 + i] = static_cast<std::byte>(row.name[i]);
    }
    return bytes;
}

// user id u64 then friend id u64.
Bytes expectedFriendRecord(std::uint64_t userId, std::uint64_t friendId) {
    Bytes bytes(16);
    putU64(bytes, 0, userId);
    putU64(bytes, 8, friendId);
    return bytes;
}

Bytes recordAt(DiskManager& disk, PageId page, std::uint16_t slot) {
    PageBuffer buffer{};
    const Status read = disk.readPage(page, PageSpan(buffer));
    if (!read.ok()) {
        return {};
    }
    SlottedPage view{PageSpan(buffer)};
    auto record = view.read(slot);
    if (!record.ok()) {
        return {};
    }
    return Bytes(record.value().begin(), record.value().end());
}

void writeBytes(const std::string& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

TEST(StoreContents, M_001_S7_rzxd_savedStoreReportsRowsLocationsPageListsAndLsnZero) {
    TempDir dir;
    const std::string path = (dir.path() / "users.gsdb").string();
    const std::vector<UserRow> rows = fiftyRows();
    const Status saved = saveUsers(path, rows, kDefaultCache);
    ASSERT_TRUE(saved.ok()) << saved.message();

    auto opened = DiskManager::openReadOnly(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();

    // Page lists in file order, taken from the page types on disk.
    std::vector<PageId> userPages;
    std::vector<PageId> friendPages;
    for (PageId id = 0; id < disk.pageCount(); ++id) {
        PageBuffer buffer{};
        const Status read = disk.readPage(id, PageSpan(buffer));
        ASSERT_TRUE(read.ok()) << read.message();
        if (pageType(buffer) == PageType::UserRecords) {
            userPages.push_back(id);
        } else if (pageType(buffer) == PageType::FriendRecords) {
            friendPages.push_back(id);
        }
    }
    ASSERT_GE(userPages.size(), 2u);
    ASSERT_GE(friendPages.size(), 1u);

    BufferPool pool(disk, kDefaultCache);
    auto contents = readStoreContents(pool, disk.pageCount(), path);
    ASSERT_TRUE(contents.ok()) << contents.status().message();
    const auto& store = contents.value();

    EXPECT_EQ(store.rows, rows);
    EXPECT_EQ(store.userPages, userPages);
    EXPECT_EQ(store.friendPages, friendPages);
    EXPECT_EQ(store.maxPageLsn, 0u);

    ASSERT_EQ(store.userLocations.size(), 50u);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& at = store.userLocations[i];
        EXPECT_EQ(recordAt(disk, at.page, at.slot), expectedUserRecord(rows[i])) << "user " << i;
    }

    std::size_t friendEntries = 0;
    for (const UserRow& row : rows) {
        friendEntries += row.friends.size();
    }
    ASSERT_EQ(store.friendLocations.size(), friendEntries);
    std::size_t next = 0;
    for (const UserRow& row : rows) {
        for (std::uint64_t friendId : row.friends) {
            const auto& entry = store.friendLocations[next++];
            EXPECT_EQ(entry.userId, row.id);
            EXPECT_EQ(entry.friendId, friendId);
            EXPECT_EQ(recordAt(disk, entry.at.page, entry.at.slot),
                      expectedFriendRecord(row.id, friendId))
                << "friendship " << row.id << "->" << friendId;
        }
    }

    EXPECT_EQ(encodeUserRecord(rows[3]), expectedUserRecord(rows[3]));
    const auto friendRecord = encodeFriendRecord(7, 42);
    EXPECT_EQ(Bytes(friendRecord.begin(), friendRecord.end()), expectedFriendRecord(7, 42));
}

TEST(StoreContents, M_001_S8_rzxd_walLongerThanHeaderIsNeedsRecoveryAndHeaderOnlyLoads) {
    TempDir dir;
    const std::string path = (dir.path() / "users.gsdb").string();
    const std::string wal = path + ".wal";
    const std::vector<UserRow> rows = fiftyRows();
    const Status saved = saveUsers(path, rows, kDefaultCache);
    ASSERT_TRUE(saved.ok()) << saved.message();
    EXPECT_EQ(walPathFor(path), wal);

    writeBytes(wal, std::string(33, '\x07'));
    auto refused = loadUsers(path, kDefaultCache);
    ASSERT_FALSE(refused.ok());
    EXPECT_EQ(refused.status().code(), StatusCode::NeedsRecovery);
    EXPECT_NE(refused.status().message().find(wal), std::string::npos)
        << refused.status().message();

    std::filesystem::remove(wal);
    const Status fresh = WriteAheadLog::writeFresh(wal, 1);
    ASSERT_TRUE(fresh.ok()) << fresh.message();
    ASSERT_EQ(std::filesystem::file_size(wal), 32u);
    auto loaded = loadUsers(path, kDefaultCache);
    ASSERT_TRUE(loaded.ok()) << loaded.status().message();
    EXPECT_EQ(loaded.value(), rows);
}

}  // namespace
