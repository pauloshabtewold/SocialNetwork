#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"
#include "index_test_support.h"

namespace {

namespace fs = std::filesystem;

using graphstore::storage::ConstPageSpan;
using graphstore::storage::CrashPoint;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::getU16;
using graphstore::storage::getU64;
using graphstore::storage::kPageSize;
using graphstore::storage::loadUsers;
using graphstore::storage::LookupPath;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::pageType;
using graphstore::storage::putU64;
using graphstore::storage::saveUsers;
using graphstore::storage::sealChecksum;
using graphstore::storage::SnapshotStep;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::storage::writeSnapshotAtomically;
using graphstore::test::TempDir;
using graphstore::test::durable::Bytes;
using graphstore::test::durable::copyFile;
using graphstore::test::durable::Model;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::namesCrash;
using graphstore::test::durable::normalized;
using graphstore::test::durable::readBytes;
using graphstore::test::durable::readNormalized;
using graphstore::test::durable::writeBytes;
using graphstore::test::index::idxPathOf;
using graphstore::test::index::lookupsMatch;
using graphstore::test::index::verifyOk;

constexpr std::size_t kCache = 64 * kPageSize;

std::vector<UserRow> sampleRows(std::uint64_t n, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < n; ++id) {
        rows.push_back({id, "person " + std::to_string(id), 1940 + rng() % 70,
                        10000 + rng() % 89999, {}});
    }
    for (std::uint64_t a = 0; a < n; ++a) {
        for (std::uint64_t b = a + 1; b < n; ++b) {
            if (rng() % 5 == 0) {
                rows[a].friends.push_back(b);
                rows[b].friends.push_back(a);
            }
        }
    }
    return rows;
}

::testing::AssertionResult bothPathsMatch(DurableStore& store, const std::vector<UserRow>& rows) {
    const std::vector<UserRow> expected = normalized(rows);
    auto index = lookupsMatch(store, expected, LookupPath::Index, true);
    if (!index) {
        return index;
    }
    return lookupsMatch(store, expected, LookupPath::Scan, true);
}

// M-002-S6-jjoa
TEST(IndexLifecycle, M_002_S6_jjoa_bplx_saveUsersStoreGetsIndexBuiltOnceAtOpen) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    const std::vector<UserRow> rows = sampleRows(30, 61);
    ASSERT_TRUE(saveUsers(path, rows, kCache).ok());
    ASSERT_FALSE(fs::exists(idx));
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        EXPECT_EQ(store->lastRecovery().indexRebuilt, 1u);
        EXPECT_TRUE(fs::exists(idx));
        EXPECT_TRUE(verifyOk(*store));
        EXPECT_TRUE(bothPathsMatch(*store, rows));
        ASSERT_TRUE(store->close().ok());
    }
    auto again = mustOpen(path);
    ASSERT_NE(again, nullptr);
    EXPECT_EQ(again->lastRecovery().indexRebuilt, 0u);
    EXPECT_TRUE(verifyOk(*again));
    EXPECT_TRUE(bothPathsMatch(*again, rows));
}

// M-002-S6-jjoa
TEST(IndexLifecycle, M_002_S6_jjoa_bplx_copyOfDataFileAndLogRebuildsIndex) {
    TempDir source;
    TempDir copy;
    const std::string sourcePath = (source.path() / "store.db").string();
    const std::string copyPath = (copy.path() / "store.db").string();
    Model model;
    {
        DurableOptions options;
        options.checkpointRecords = 1000000;
        auto store = mustOpen(sourcePath, options);
        ASSERT_NE(store, nullptr);
        for (std::uint64_t id = 0; id < 25; ++id) {
            const UserRow row{id, "copied " + std::to_string(id), 1970 + id, 60000 + id, {}};
            ASSERT_TRUE(store->addUser(row).ok());
            model.addUser(row);
        }
        for (std::uint64_t a = 0; a + 3 < 25; a += 2) {
            ASSERT_TRUE(store->addFriendship(a, a + 3).ok());
            model.addFriendship(a, a + 3);
        }
        ASSERT_TRUE(store->removeFriendship(4, 7).ok());
        model.removeFriendship(4, 7);
        ASSERT_GT(store->logRecordCount(), 0u);
        // Dropped without close: the log keeps its records, as after a crash.
    }
    copyFile(sourcePath, copyPath);
    copyFile(walPathFor(sourcePath), walPathFor(copyPath));
    ASSERT_FALSE(fs::exists(idxPathOf(copyPath)));
    {
        auto store = mustOpen(copyPath);
        ASSERT_NE(store, nullptr);
        EXPECT_EQ(store->lastRecovery().indexRebuilt, 1u);
        EXPECT_TRUE(fs::exists(idxPathOf(copyPath)));
        EXPECT_TRUE(verifyOk(*store));
        EXPECT_EQ(readNormalized(*store), model.rows());
        EXPECT_TRUE(lookupsMatch(*store, model.rows(), LookupPath::Index, true));
        ASSERT_TRUE(store->close().ok());
    }
    auto again = mustOpen(copyPath);
    ASSERT_NE(again, nullptr);
    EXPECT_EQ(again->lastRecovery().indexRebuilt, 0u);
    EXPECT_TRUE(verifyOk(*again));
    EXPECT_TRUE(lookupsMatch(*again, model.rows(), LookupPath::Index, true));
}

// M-002-S6-jjoa
TEST(IndexLifecycle, M_002_S6_jjoa_bplx_leftoverIndexTempIsReplacedByRebuild) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    const std::string tmp = idx + ".tmp";
    const std::vector<UserRow> rows = sampleRows(20, 62);
    ASSERT_TRUE(saveUsers(path, rows, kCache).ok());
    writeBytes(tmp, Bytes(5000, std::byte{0xAB}));
    ASSERT_TRUE(fs::exists(tmp));

    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    EXPECT_EQ(store->lastRecovery().indexRebuilt, 1u);
    EXPECT_FALSE(fs::exists(tmp));
    EXPECT_TRUE(fs::exists(idx));
    EXPECT_TRUE(verifyOk(*store));
    EXPECT_TRUE(bothPathsMatch(*store, rows));
}

// M-002-S7-jjoa
TEST(IndexLifecycle, M_002_S7_jjoa_bplx_indexBoundToOlderRecordsIsRebuilt) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    const std::string aside = (dir.path() / "aside.idx").string();
    Model model;
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        for (std::uint64_t id = 0; id < 10; ++id) {
            const UserRow row{id, "kept " + std::to_string(id), 1990, 70000 + id, {}};
            ASSERT_TRUE(store->addUser(row).ok());
            model.addUser(row);
        }
        ASSERT_TRUE(store->addFriendship(1, 2).ok());
        model.addFriendship(1, 2);
        ASSERT_TRUE(store->close().ok());
    }
    fs::rename(idx, aside);
    {
        // A mutation made while path.idx is moved aside.
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        EXPECT_EQ(store->lastRecovery().indexRebuilt, 1u);
        const UserRow row{10, "later 10", 1999, 70010, {}};
        ASSERT_TRUE(store->addUser(row).ok());
        model.addUser(row);
        ASSERT_TRUE(store->addFriendship(3, 10).ok());
        model.addFriendship(3, 10);
        ASSERT_TRUE(store->close().ok());
    }
    fs::rename(aside, idx);

    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    EXPECT_EQ(store->lastRecovery().indexRebuilt, 1u);
    EXPECT_TRUE(verifyOk(*store));
    EXPECT_TRUE(lookupsMatch(*store, model.rows(), LookupPath::Index, true));
}

// M-002-S7-jjoa
TEST(IndexLifecycle, M_002_S7_jjoa_bplx_replaceAllIndexBesideSaveUsersStoreOfEqualCountsIsRebuilt) {
    TempDir dir;
    const std::string pathA = (dir.path() / "a.db").string();
    const std::string pathB = (dir.path() / "b.db").string();
    std::vector<UserRow> rowsA;
    for (std::uint64_t id = 0; id < 6; ++id) {
        rowsA.push_back({id, "same " + std::to_string(id), 1985, 41000 + id, {}});
    }
    std::vector<UserRow> rowsB = rowsA;
    // Two friendships each, so equal user and friendship counts, other pairs.
    rowsA[0].friends = {1};
    rowsA[1].friends = {0};
    rowsA[2].friends = {3};
    rowsA[3].friends = {2};
    rowsB[0].friends = {2};
    rowsB[2].friends = {0};
    rowsB[1].friends = {3};
    rowsB[3].friends = {1};
    {
        auto store = mustOpen(pathA);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->replaceAll(rowsA).ok());
        ASSERT_TRUE(store->close().ok());
    }
    ASSERT_TRUE(saveUsers(pathB, rowsB, kCache).ok());
    ASSERT_TRUE(fs::exists(idxPathOf(pathA)));
    copyFile(idxPathOf(pathA), idxPathOf(pathB));

    auto store = mustOpen(pathB);
    ASSERT_NE(store, nullptr);
    EXPECT_EQ(store->lastRecovery().indexRebuilt, 1u);
    EXPECT_TRUE(verifyOk(*store));
    EXPECT_TRUE(bothPathsMatch(*store, rowsB));
}

// M-002-S8-jjoa
TEST(IndexLifecycle, M_002_S8_jjoa_bplx_crashAfterIndexRemoveKeepsOldDataAndRebuildsAtReopen) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    const std::vector<UserRow> oldRows = sampleRows(15, 81);
    const std::vector<UserRow> newRows = sampleRows(9, 82);
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->replaceAll(oldRows).ok());
        ASSERT_TRUE(store->close().ok());
    }
    ASSERT_TRUE(fs::exists(idx));
    {
        DurableOptions options;
        options.crashPoint = CrashPoint::ReplaceAfterIndexRemove;
        auto store = mustOpen(path, options);
        ASSERT_NE(store, nullptr);
        const Status crashed = store->replaceAll(newRows);
        EXPECT_TRUE(namesCrash(crashed, "ReplaceAfterIndexRemove")) << crashed.message();
    }
    EXPECT_FALSE(fs::exists(idx));
    auto onDisk = loadUsers(path, kCache);
    ASSERT_TRUE(onDisk.ok()) << onDisk.status().message();
    EXPECT_EQ(normalized(onDisk.value()), normalized(oldRows));

    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    EXPECT_EQ(store->lastRecovery().indexRebuilt, 1u);
    EXPECT_TRUE(fs::exists(idx));
    EXPECT_TRUE(verifyOk(*store));
    EXPECT_EQ(readNormalized(*store), normalized(oldRows));
    EXPECT_TRUE(bothPathsMatch(*store, oldRows));
}

// M-002-S8-jjoa
TEST(IndexLifecycle, M_002_S8_jjoa_bplx_snapshotRemovesIndexBeforeRename) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    const std::vector<UserRow> oldRows = sampleRows(8, 83);
    const std::vector<UserRow> newRows = sampleRows(5, 84);
    ASSERT_TRUE(saveUsers(path, oldRows, kCache).ok());
    const Bytes oldBytes = readBytes(path);
    writeBytes(idx, Bytes(3 * kPageSize, std::byte{0x5A}));

    bool sawIndexRemoved = false;
    bool idxGoneAtStep = false;
    bool dataOldAtStep = false;
    const Status stopped = writeSnapshotAtomically(path, newRows, kCache, [&](SnapshotStep step) {
        if (step != SnapshotStep::IndexRemoved) {
            return Status::okStatus();
        }
        sawIndexRemoved = true;
        idxGoneAtStep = !fs::exists(idx);
        dataOldAtStep = readBytes(path) == oldBytes;
        return Status(StatusCode::IoError, "stopped at IndexRemoved");
    });
    EXPECT_FALSE(stopped.ok());
    EXPECT_TRUE(sawIndexRemoved);
    EXPECT_TRUE(idxGoneAtStep);
    EXPECT_TRUE(dataOldAtStep);
    EXPECT_EQ(readBytes(path), oldBytes);
    EXPECT_FALSE(fs::exists(idx));

    // saveUsers removes a path.idx beside the store it replaces.
    writeBytes(idx, Bytes(3 * kPageSize, std::byte{0x5A}));
    ASSERT_TRUE(saveUsers(path, newRows, kCache).ok());
    EXPECT_FALSE(fs::exists(idx));
    auto loaded = loadUsers(path, kCache);
    ASSERT_TRUE(loaded.ok()) << loaded.status().message();
    EXPECT_EQ(normalized(loaded.value()), normalized(newRows));
}

bool namesIndexPage(const Status& status, const std::string& idx) {
    return status.code() == StatusCode::Corruption &&
           status.message().find(idx) != std::string::npos &&
           status.message().find("page") != std::string::npos;
}

// M-002-S9-jjoa
TEST(IndexLifecycle, M_002_S9_jjoa_bplx_flippedIndexByteIsCorruptionAndNotRebuilt) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    const std::vector<UserRow> rows = sampleRows(30, 91);
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->replaceAll(rows).ok());
        ASSERT_TRUE(store->close().ok());
    }
    Bytes bytes = readBytes(idx);
    // The meta page and one root leaf per tree at least.
    ASSERT_GE(bytes.size(), 3 * kPageSize);
    bytes[kPageSize + 2000] ^= std::byte{0x01};
    writeBytes(idx, bytes);

    {
        auto opened = DurableStore::open(path);
        if (!opened.ok()) {
            EXPECT_TRUE(namesIndexPage(opened.status(), idx)) << opened.status().message();
        } else {
            DurableStore& store = *opened.value();
            EXPECT_EQ(store.lastRecovery().indexRebuilt, 0u);
            std::optional<Status> firstError;
            for (std::uint64_t id = 0; id < rows.size() && !firstError; ++id) {
                auto user = store.findUser(id, LookupPath::Index);
                if (!user.ok()) {
                    firstError = user.status();
                    break;
                }
                auto friends = store.friendsOf(id, LookupPath::Index);
                if (!friends.ok()) {
                    firstError = friends.status();
                }
            }
            ASSERT_TRUE(firstError.has_value()) << "no Index lookup saw the damaged page";
            EXPECT_TRUE(namesIndexPage(*firstError, idx)) << firstError->message();
        }
    }
    EXPECT_EQ(readBytes(idx), bytes) << "path.idx was rewritten";
}

// M-002-S9-jjoa
TEST(IndexLifecycle, M_002_S9_jjoa_bplx_symlinkAtIndexPathIsIoError) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    const std::string real = (dir.path() / "real.idx").string();
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->replaceAll(sampleRows(10, 92)).ok());
        ASSERT_TRUE(store->close().ok());
    }
    fs::rename(idx, real);
    const Bytes realBytes = readBytes(real);
    fs::create_symlink(real, idx);

    auto opened = DurableStore::open(path);
    ASSERT_FALSE(opened.ok());
    EXPECT_EQ(opened.status().code(), StatusCode::IoError) << opened.status().message();
    EXPECT_NE(opened.status().message().find(idx), std::string::npos)
        << opened.status().message();
    EXPECT_TRUE(fs::is_symlink(idx));
    EXPECT_EQ(readBytes(real), realBytes);
}

// M-002-S10-jjoa
TEST(IndexLifecycle, M_002_S10_jjoa_bplx_resealedPageMissingFriendshipKeyFailsVerify) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < 300; ++id) {
        rows.push_back({id, "u" + std::to_string(id), 1975, 20000 + id, {}});
    }
    // Friendships i - (i + 13) for i in 200..259: the largest friendship key
    // is (272, 259).
    for (std::uint64_t i = 200; i < 260; ++i) {
        rows[i].friends.push_back(i + 13);
        rows[i + 13].friends.push_back(i);
    }
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->replaceAll(rows).ok());
        ASSERT_TRUE(store->close().ok());
    }

    // The last friendships leaf: an IndexLeaf of kind 2 with no next leaf.
    Bytes bytes = readBytes(idx);
    std::optional<std::size_t> lastLeaf;
    for (std::size_t offset = 0; offset + kPageSize <= bytes.size(); offset += kPageSize) {
        ConstPageSpan page(bytes.data() + offset, kPageSize);
        if (pageType(page) == PageType::IndexLeaf && getU16(page, 34) == 2 &&
            getU64(page, 40) == 0) {
            ASSERT_FALSE(lastLeaf.has_value()) << "two friendships leaves without a next leaf";
            lastLeaf = offset;
        }
    }
    ASSERT_TRUE(lastLeaf.has_value());
    PageSpan leaf(bytes.data() + *lastLeaf, kPageSize);
    const std::uint16_t count = getU16(leaf, 32);
    ASSERT_GT(count, 0u);
    const std::size_t entry = 48 + 16 * (count - 1u);
    ASSERT_EQ(getU64(leaf, entry), 272u);
    ASSERT_EQ(getU64(leaf, entry + 8), 259u);
    // (272, 259) becomes (272, 7777777): still the largest key and the entry
    // count is unchanged, so the tree stays well formed but lacks (272, 259).
    putU64(leaf, entry + 8, 7777777);
    sealChecksum(leaf);
    writeBytes(idx, bytes);

    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    EXPECT_EQ(store->lastRecovery().indexRebuilt, 0u);
    const Status verified = store->verifyIndex();
    EXPECT_EQ(verified.code(), StatusCode::Corruption) << verified.message();
    EXPECT_NE(verified.message().find(idx), std::string::npos) << verified.message();
    EXPECT_NE(verified.message().find("272"), std::string::npos) << verified.message();
    EXPECT_NE(verified.message().find("259"), std::string::npos) << verified.message();

    auto friends = store->friendsOf(272, LookupPath::Scan);
    ASSERT_TRUE(friends.ok()) << friends.status().message();
    EXPECT_EQ(friends.value(), (std::vector<std::uint64_t>{259}));
    auto present = store->isFriend(272, 259, LookupPath::Scan);
    ASSERT_TRUE(present.ok()) << present.status().message();
    EXPECT_TRUE(present.value());
}

}  // namespace
