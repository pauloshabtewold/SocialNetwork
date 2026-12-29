#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "db/durable_network.h"
#include "network.h"
#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"
#include "user.h"
#include "durable_test_support.h"
#include "index_test_support.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::storage::DurableStore;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::test::TempDir;
using graphstore::test::durable::copyFile;
using graphstore::test::durable::Model;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::normalized;
using graphstore::test::index::idxPathOf;

constexpr std::uint64_t kUsers = 40;

// Adds kUsers users and seeded friendships to store and model until ops
// operations (users first) have been applied.
void applySeeded(DurableStore& store, Model& model, std::uint64_t ops, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::uint64_t done = 0;
    for (std::uint64_t id = 0; id < kUsers && done < ops; ++id, ++done) {
        const UserRow row{id, "u" + std::to_string(id) + std::string(rng() % 20, 'x'),
                          1940 + rng() % 70, 10000 + rng() % 90000, {}};
        const auto added = store.addUser(row);
        ASSERT_TRUE(added.ok()) << added.message();
        model.addUser(row);
    }
    while (done < ops) {
        const std::uint64_t a = rng() % kUsers;
        const std::uint64_t b = rng() % kUsers;
        if (a == b || model.hasFriendship(a, b)) {
            continue;
        }
        const auto added = store.addFriendship(a, b);
        ASSERT_TRUE(added.ok()) << added.message();
        model.addFriendship(a, b);
        ++done;
    }
}

// Copies the store files that exist (data, log, index) from one path to another.
void copyStore(const std::string& from, const std::string& to) {
    for (const auto& [src, dst] : {std::pair{from, to}, std::pair{walPathFor(from), walPathFor(to)},
                                   std::pair{idxPathOf(from), idxPathOf(to)}}) {
        if (std::filesystem::exists(src)) {
            copyFile(src, dst);
        }
    }
}

// Opens path with openWithRows and checks the rows against readAll right
// after open (field by field, in the same order) and against the model.
void expectRowsMatch(const std::string& path, const std::vector<UserRow>& expected,
                     std::uint64_t recordsScanned, std::uint64_t indexRebuilt) {
    auto opened = DurableStore::openWithRows(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    ASSERT_NE(opened.value().store, nullptr);
    DurableStore& store = *opened.value().store;
    const std::vector<UserRow>& rows = opened.value().rows;
    EXPECT_EQ(store.lastRecovery().recordsScanned, recordsScanned);
    EXPECT_EQ(store.lastRecovery().indexRebuilt, indexRebuilt);

    auto all = store.readAll();
    ASSERT_TRUE(all.ok()) << all.status().message();
    ASSERT_EQ(rows.size(), all.value().size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const UserRow& got = rows[i];
        const UserRow& want = all.value()[i];
        EXPECT_EQ(got.id, want.id) << "row " << i;
        EXPECT_EQ(got.name, want.name) << "row " << i;
        EXPECT_EQ(got.birthYear, want.birthYear) << "row " << i;
        EXPECT_EQ(got.zip, want.zip) << "row " << i;
        EXPECT_EQ(got.friends, want.friends) << "row " << i;
    }
    EXPECT_EQ(normalized(rows), expected);
}

// DurableNetwork::open on the copy holds the same users and friend sets.
void expectNetworkMatches(const std::string& path, const std::vector<UserRow>& expected) {
    auto opened = DurableNetwork::open(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    Network& network = opened.value()->network();
    ASSERT_EQ(network.numUsers(), expected.size());
    for (std::size_t id = 0; id < expected.size(); ++id) {
        User* user = network.getUser(id);
        ASSERT_NE(user, nullptr) << "user " << id;
        EXPECT_EQ(static_cast<std::uint64_t>(user->getId()), expected[id].id);
        EXPECT_EQ(user->getName(), expected[id].name) << "user " << id;
        EXPECT_EQ(static_cast<std::uint64_t>(user->getYear()), expected[id].birthYear);
        EXPECT_EQ(static_cast<std::uint64_t>(user->getZip()), expected[id].zip);
        std::vector<std::size_t> friends = user->getFriends();
        std::sort(friends.begin(), friends.end());
        const std::vector<std::size_t> want(expected[id].friends.begin(),
                                            expected[id].friends.end());
        EXPECT_EQ(friends, want) << "user " << id;
    }
}

// M-002-S3-pnvy
TEST(M7_OpenRows, M_002_S3_pnvy_cleanStoreRowsEqualReadAll) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    const std::string copy = (dir.path() / "copy.gsdb").string();
    Model model;
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        applySeeded(*store, model, 120, 7001);
        ASSERT_TRUE(store->close().ok());
    }
    copyStore(path, copy);
    expectRowsMatch(path, model.rows(), 0, 0);
    expectNetworkMatches(copy, model.rows());
}

// M-002-S3-pnvy
TEST(M7_OpenRows, M_002_S3_pnvy_storeRecoveredFromSixtyFourLoggedOpsRowsEqualReadAll) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    const std::string copy = (dir.path() / "copy.gsdb").string();
    Model model;
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        applySeeded(*store, model, 64, 7002);
        ASSERT_EQ(store->logRecordCount(), 64u);
        // Dropped without close: the next open replays the 64 records.
    }
    copyStore(path, copy);
    expectRowsMatch(path, model.rows(), 64, 0);
    expectNetworkMatches(copy, model.rows());
}

// M-002-S3-pnvy
TEST(M7_OpenRows, M_002_S3_pnvy_storeWithoutIdxRowsEqualReadAll) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    const std::string copy = (dir.path() / "copy.gsdb").string();
    Model model;
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        applySeeded(*store, model, 150, 7003);
        ASSERT_TRUE(store->close().ok());
    }
    ASSERT_TRUE(std::filesystem::remove(idxPathOf(path)));
    copyStore(path, copy);
    ASSERT_FALSE(std::filesystem::exists(idxPathOf(copy)));
    expectRowsMatch(path, model.rows(), 0, 1);
    expectNetworkMatches(copy, model.rows());
}

}  // namespace
