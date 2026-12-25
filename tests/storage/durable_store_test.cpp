#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/slotted_page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"

namespace {

using graphstore::storage::ConstPageSpan;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::kPageSize;
using graphstore::storage::kWalHeaderSize;
using graphstore::storage::loadUsers;
using graphstore::storage::Lsn;
using graphstore::storage::PageId;
using graphstore::storage::PageImage;
using graphstore::storage::PageType;
using graphstore::storage::pageType;
using graphstore::storage::putU64;
using graphstore::storage::saveUsers;
using graphstore::storage::SlottedPage;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::storage::WriteAheadLog;
using graphstore::test::TempDir;
using graphstore::test::durable::Bytes;
using graphstore::test::durable::copyFile;
using graphstore::test::durable::Model;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::normalized;
using graphstore::test::durable::pageTypesInFileOrder;
using graphstore::test::durable::patchPageLsn;
using graphstore::test::durable::readNormalized;

constexpr std::size_t kCache = 64 * 4096;
constexpr std::uint64_t kNoCheckpoint = 1000000;

UserRow seededUser(std::uint64_t id, std::mt19937& rng) {
    return {id, "user " + std::to_string(id) + std::string(rng() % 40, 'x'), 1940 + rng() % 70,
            10000 + rng() % 89999, {}};
}

std::uint64_t walSize(const std::string& path) {
    return std::filesystem::file_size(walPathFor(path));
}

struct LoggedRecord {
    Lsn lsn;
    std::vector<PageImage> images;
};

std::vector<LoggedRecord> loggedRecords(const std::string& walPath) {
    std::vector<LoggedRecord> records;
    auto log = WriteAheadLog::open(walPath);
    if (!log.ok()) {
        ADD_FAILURE() << "WriteAheadLog::open(" << walPath << "): " << log.status().message();
        return records;
    }
    const Status replayed = log.value().replay([&](Lsn lsn, std::span<const PageImage> images) {
        records.push_back({lsn, std::vector<PageImage>(images.begin(), images.end())});
        return Status::okStatus();
    });
    EXPECT_TRUE(replayed.ok()) << replayed.message();
    return records;
}

const PageImage* imageOfType(const LoggedRecord& record, PageType type) {
    for (const PageImage& image : record.images) {
        if (pageType(ConstPageSpan(image.bytes)) == type) {
            return &image;
        }
    }
    return nullptr;
}

// user id u64 then friend id u64, the friendship record layout of user_store.h.
Bytes expectedFriendRecord(std::uint64_t userId, std::uint64_t friendId) {
    Bytes bytes(16);
    putU64(bytes, 0, userId);
    putU64(bytes, 8, friendId);
    return bytes;
}

// M-002-S7-rzxd
TEST(DurableStore, M_002_S7_rzxd_seededMutationsMatchModelAfterClose) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);

    std::mt19937 rng(7007);
    Model model;
    for (std::uint64_t id = 0; id < 1000; ++id) {
        const UserRow row = seededUser(id, rng);
        const Status added = store->addUser(row);
        ASSERT_TRUE(added.ok()) << "addUser " << id << ": " << added.message();
        model.addUser(row);
    }

    std::vector<std::pair<std::uint64_t, std::uint64_t>> present;
    while (present.size() < 3000) {
        const std::uint64_t a = rng() % 1000;
        const std::uint64_t b = rng() % 1000;
        if (a == b || model.hasFriendship(a, b)) {
            continue;
        }
        const Status added = store->addFriendship(a, b);
        ASSERT_TRUE(added.ok()) << "addFriendship " << a << "-" << b << ": " << added.message();
        model.addFriendship(a, b);
        present.emplace_back(a, b);
    }
    for (int i = 0; i < 1000; ++i) {
        const std::size_t pick = rng() % present.size();
        const auto [a, b] = present[pick];
        present[pick] = present.back();
        present.pop_back();
        const Status removed = store->removeFriendship(a, b);
        ASSERT_TRUE(removed.ok()) << "removeFriendship " << a << "-" << b << ": "
                                  << removed.message();
        model.removeFriendship(a, b);
    }

    EXPECT_EQ(store->userCount(), 1000u);
    // 2000 friendships remain, each stored in both directions.
    EXPECT_EQ(store->friendRecordCount(), 4000u);
    const Status closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
    store.reset();

    auto loaded = loadUsers(path, kCache);
    ASSERT_TRUE(loaded.ok()) << loaded.status().message();
    EXPECT_EQ(normalized(loaded.value()), model.rows());
}

// M-002-S8-rzxd
TEST(DurableStore, M_002_S8_rzxd_fullUserPageRelocatesFirstFriendPage) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    DurableOptions options;
    options.checkpointRecords = kNoCheckpoint;
    auto store = mustOpen(path, options);
    ASSERT_NE(store, nullptr);

    // A 1000-byte name makes a 1028-byte user record: three fill a page's
    // 4060 free bytes with their slots (3 * 1032 = 3096) and a fourth does not.
    Model model;
    auto addUser = [&](std::uint64_t id) {
        const UserRow row{id, std::string(1000, static_cast<char>('a' + id)), 1980 + id,
                          90000 + id, {}};
        const Status added = store->addUser(row);
        ASSERT_TRUE(added.ok()) << "addUser " << id << ": " << added.message();
        model.addUser(row);
    };
    addUser(0);
    addUser(1);
    const Status befriended = store->addFriendship(0, 1);
    ASSERT_TRUE(befriended.ok()) << befriended.message();
    model.addFriendship(0, 1);
    addUser(2);

    const std::uint64_t recordsBefore = store->logRecordCount();
    addUser(3);
    EXPECT_EQ(store->logRecordCount(), recordsBefore + 1);

    const std::string walCopy = (dir.path() / "copy.wal").string();
    copyFile(walPathFor(path), walCopy);
    EXPECT_EQ(readNormalized(*store), model.rows());
    const Status closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
    store.reset();

    const std::vector<LoggedRecord> records = loggedRecords(walCopy);
    ASSERT_EQ(records.size(), 5u);
    // Record 3 is the addFriendship: it put the friend records on the first
    // friend page.
    const PageImage* firstFriendPage = imageOfType(records[2], PageType::FriendRecords);
    ASSERT_NE(firstFriendPage, nullptr);
    const PageId relocatedFrom = firstFriendPage->id;

    // Record 5 is the addUser that overflowed: one record holds the reformatted
    // user page at the old friend page id and the moved friend page after it.
    const PageImage* newUserPage = nullptr;
    const PageImage* movedFriendPage = nullptr;
    for (const PageImage& image : records[4].images) {
        const PageType type = pageType(ConstPageSpan(image.bytes));
        if (image.id == relocatedFrom && type == PageType::UserRecords) {
            newUserPage = &image;
        }
        if (image.id == relocatedFrom + 1 && type == PageType::FriendRecords) {
            movedFriendPage = &image;
        }
    }
    ASSERT_NE(newUserPage, nullptr);
    ASSERT_NE(movedFriendPage, nullptr);
    std::array<std::byte, kPageSize> movedBytes = movedFriendPage->bytes;
    SlottedPage moved{graphstore::storage::PageSpan(movedBytes)};
    ASSERT_EQ(moved.slotCount(), 2u);
    std::set<Bytes> movedRecords;
    for (std::uint16_t slot = 0; slot < 2; ++slot) {
        auto read = moved.read(slot);
        ASSERT_TRUE(read.ok()) << read.status().message();
        movedRecords.insert(Bytes(read.value().begin(), read.value().end()));
    }
    EXPECT_EQ(movedRecords,
              (std::set<Bytes>{expectedFriendRecord(0, 1), expectedFriendRecord(1, 0)}));

    const std::vector<PageType> types = pageTypesInFileOrder(path);
    ASSERT_EQ(types.size(), relocatedFrom + 2);
    EXPECT_EQ(types.front(), PageType::Meta);
    EXPECT_EQ(types[relocatedFrom], PageType::UserRecords);
    EXPECT_EQ(types.back(), PageType::FriendRecords);
    bool seenFriendPage = false;
    for (std::size_t id = 1; id < types.size(); ++id) {
        if (types[id] == PageType::FriendRecords) {
            seenFriendPage = true;
        } else {
            EXPECT_EQ(types[id], PageType::UserRecords) << "page " << id;
            EXPECT_FALSE(seenFriendPage) << "user page " << id << " after a friend page";
        }
    }

    auto loaded = loadUsers(path, kCache);
    ASSERT_TRUE(loaded.ok()) << loaded.status().message();
    EXPECT_EQ(normalized(loaded.value()), model.rows());
}

// M-002-S9-rzxd
TEST(DurableStore, M_002_S9_rzxd_invalidMutationsLeaveTheLogUnchanged) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    DurableOptions options;
    options.checkpointRecords = kNoCheckpoint;
    auto store = mustOpen(path, options);
    ASSERT_NE(store, nullptr);
    for (std::uint64_t id = 0; id < 3; ++id) {
        const Status added = store->addUser({id, "member " + std::to_string(id), 1990, 30000, {}});
        ASSERT_TRUE(added.ok()) << added.message();
    }
    const Status befriended = store->addFriendship(0, 1);
    ASSERT_TRUE(befriended.ok()) << befriended.message();

    const std::uint64_t sizeBefore = walSize(path);
    const std::uint64_t recordsBefore = store->logRecordCount();
    auto expectRefused = [&](const Status& status, StatusCode code, const std::string& names) {
        EXPECT_EQ(status.code(), code) << status.message();
        EXPECT_NE(status.message().find(names), std::string::npos) << status.message();
        EXPECT_EQ(walSize(path), sizeBefore) << names;
        EXPECT_EQ(store->logRecordCount(), recordsBefore) << names;
    };

    expectRefused(store->addFriendship(0, 99), StatusCode::InvalidArgument, "unknown user 99");
    expectRefused(store->addFriendship(98, 0), StatusCode::InvalidArgument, "unknown user 98");
    expectRefused(store->removeFriendship(0, 97), StatusCode::InvalidArgument, "unknown user 97");
    expectRefused(store->addFriendship(2, 2), StatusCode::InvalidArgument,
                  "user 2 cannot befriend itself");
    expectRefused(store->addFriendship(0, 1), StatusCode::InvalidArgument,
                  "friendship 0-1 already exists");
    expectRefused(store->addFriendship(1, 0), StatusCode::InvalidArgument,
                  "friendship 1-0 already exists");
    expectRefused(store->removeFriendship(0, 2), StatusCode::InvalidArgument,
                  "friendship 0-2 does not exist");
    expectRefused(store->addUser({3, std::string(4029, 'n'), 1990, 30000, {}}),
                  StatusCode::RecordTooLarge, "user 3");

    // The longest allowed name, 4028 bytes, is accepted.
    const Status longest = store->addUser({3, std::string(4028, 'n'), 1990, 30000, {}});
    EXPECT_TRUE(longest.ok()) << longest.message();
    EXPECT_EQ(store->logRecordCount(), recordsBefore + 1);
}

// M-002-S10-rzxd
TEST(DurableStore, M_002_S10_rzxd_secondOpenIsRefusedUntilClose) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    auto first = mustOpen(path);
    ASSERT_NE(first, nullptr);

    auto second = DurableStore::open(path);
    ASSERT_FALSE(second.ok());
    EXPECT_EQ(second.status().code(), StatusCode::IoError);
    EXPECT_NE(second.status().message().find(path), std::string::npos)
        << second.status().message();

    const Status closed = first->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
    auto third = DurableStore::open(path);
    EXPECT_TRUE(third.ok()) << third.status().message();
}

// M-002-S11-rzxd
TEST(DurableStore, M_002_S11_rzxd_storeWithoutLogGetsHeaderOnlyLog) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    std::mt19937 rng(1111);
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < 20; ++id) {
        rows.push_back(seededUser(id, rng));
    }
    for (std::uint64_t id = 0; id + 1 < 20; ++id) {
        rows[id].friends.push_back(id + 1);
        rows[id + 1].friends.push_back(id);
    }
    const Status saved = saveUsers(path, rows, kCache);
    ASSERT_TRUE(saved.ok()) << saved.message();
    ASSERT_FALSE(std::filesystem::exists(walPathFor(path)));
    // A page LSN above 0 shows the log starts past it, not just at 1.
    patchPageLsn(path, 1, 77);

    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        EXPECT_EQ(readNormalized(*store), normalized(rows));
    }

    ASSERT_TRUE(std::filesystem::exists(walPathFor(path)));
    EXPECT_EQ(walSize(path), kWalHeaderSize);
    auto log = WriteAheadLog::open(walPathFor(path));
    ASSERT_TRUE(log.ok()) << log.status().message();
    EXPECT_GT(log.value().startLsn(), 77u);
    EXPECT_EQ(log.value().recordCount(), 0u);

    auto loaded = loadUsers(path, kCache);
    ASSERT_TRUE(loaded.ok()) << loaded.status().message();
    EXPECT_EQ(normalized(loaded.value()), normalized(rows));
}

// M-002-S12-rzxd
TEST(DurableStore, M_002_S12_rzxd_pageLsnAtNextLsnIsCorruption) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        for (std::uint64_t id = 0; id < 3; ++id) {
            const Status added = store->addUser({id, "member", 1990, 30000, {}});
            ASSERT_TRUE(added.ok()) << added.message();
        }
        const Status closed = store->close();
        ASSERT_TRUE(closed.ok()) << closed.message();
    }
    Lsn nextLsn = 0;
    {
        auto log = WriteAheadLog::open(walPathFor(path));
        ASSERT_TRUE(log.ok()) << log.status().message();
        nextLsn = log.value().nextLsn();
    }
    ASSERT_GT(nextLsn, 0u);
    patchPageLsn(path, 1, nextLsn);

    auto reopened = DurableStore::open(path);
    ASSERT_FALSE(reopened.ok());
    EXPECT_EQ(reopened.status().code(), StatusCode::Corruption);
    EXPECT_NE(reopened.status().message().find(path), std::string::npos)
        << reopened.status().message();
    EXPECT_NE(reopened.status().message().find("page 1"), std::string::npos)
        << reopened.status().message();
}

// M-002-S13-rzxd
TEST(DurableStore, M_002_S13_rzxd_replaceAllLeavesHeaderOnlyLogAndRefusesSaveUsers) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    std::mt19937 rng(1313);
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < 300; ++id) {
        rows.push_back(seededUser(id, rng));
    }
    for (int i = 0; i < 600; ++i) {
        const std::uint64_t a = rng() % 300;
        const std::uint64_t b = rng() % 300;
        if (a == b || std::find(rows[a].friends.begin(), rows[a].friends.end(), b) !=
                          rows[a].friends.end()) {
            continue;
        }
        rows[a].friends.push_back(b);
        rows[b].friends.push_back(a);
    }

    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        for (std::uint64_t id = 0; id < 2; ++id) {
            const Status added = store->addUser({id, "old", 1970, 11111, {}});
            ASSERT_TRUE(added.ok()) << added.message();
        }
        const Status replaced = store->replaceAll(rows);
        ASSERT_TRUE(replaced.ok()) << replaced.message();
        EXPECT_EQ(walSize(path), kWalHeaderSize);
    }

    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    EXPECT_EQ(readNormalized(*store), normalized(rows));
    EXPECT_EQ(walSize(path), kWalHeaderSize);
    const Status closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
    store.reset();

    const Status saved = saveUsers(path, rows, kCache);
    EXPECT_EQ(saved.code(), StatusCode::InvalidArgument);
    EXPECT_NE(saved.message().find(walPathFor(path)), std::string::npos) << saved.message();
}

// M-002-S14-rzxd
TEST(DurableStore, M_002_S14_rzxd_checkpointRecordsBoundsTheLog) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    DurableOptions options;
    options.checkpointRecords = 4;
    Model model;
    {
        auto store = mustOpen(path, options);
        ASSERT_NE(store, nullptr);
        int writes = 0;
        // A mutation checkpoints first once the log holds 4 records, so the
        // count after write i (from 0) is i % 4 + 1.
        auto checkCount = [&] {
            EXPECT_EQ(store->logRecordCount(), static_cast<std::uint64_t>(writes % 4 + 1))
                << "after write " << writes;
            EXPECT_LE(store->logRecordCount(), 4u) << "after write " << writes;
            ++writes;
        };
        for (std::uint64_t id = 0; id < 10; ++id) {
            const UserRow row{id, "u" + std::to_string(id), 2000 + id, 40000 + id, {}};
            const Status added = store->addUser(row);
            ASSERT_TRUE(added.ok()) << added.message();
            model.addUser(row);
            checkCount();
        }
        for (std::uint64_t i = 0; i < 25; ++i) {
            const std::uint64_t a = i % 10;
            const std::uint64_t b = (a + 1 + i / 10) % 10;
            const Status added = store->addFriendship(a, b);
            ASSERT_TRUE(added.ok()) << a << "-" << b << ": " << added.message();
            model.addFriendship(a, b);
            checkCount();
        }
        for (std::uint64_t a = 0; a < 5; ++a) {
            const Status removed = store->removeFriendship(a, a + 1);
            ASSERT_TRUE(removed.ok()) << removed.message();
            model.removeFriendship(a, a + 1);
            checkCount();
        }
        EXPECT_EQ(writes, 40);
    }

    auto reopened = mustOpen(path, options);
    ASSERT_NE(reopened, nullptr);
    EXPECT_EQ(readNormalized(*reopened), model.rows());
}

}  // namespace
