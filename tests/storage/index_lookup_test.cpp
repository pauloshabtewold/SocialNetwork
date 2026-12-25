#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "db/durable_network.h"
#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"
#include "index_test_support.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::storage::CrashPoint;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::LookupPath;
using graphstore::storage::Result;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::test::TempDir;
using graphstore::test::durable::Model;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::namesCrash;
using graphstore::test::durable::normalized;
using graphstore::test::index::lookupsMatch;
using graphstore::test::index::verifyOk;
using graphstore::test::index::withoutFriends;

// Users 0..n-1 with seeded fields and `friendships` distinct seeded pairs,
// listed in both users' rows.
std::vector<UserRow> seededRows(std::uint64_t n, std::size_t friendships, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < n; ++id) {
        rows.push_back({id, "user " + std::to_string(id) + std::string(rng() % 30, 'n'),
                        1930 + rng() % 90, 10000 + rng() % 89999, {}});
    }
    Model model;
    model.replaceAll(rows);
    std::size_t added = 0;
    while (added < friendships) {
        const std::uint64_t a = rng() % n;
        const std::uint64_t b = rng() % n;
        if (a == b || model.hasFriendship(a, b)) {
            continue;
        }
        model.addFriendship(a, b);
        rows[a].friends.push_back(b);
        rows[b].friends.push_back(a);
        ++added;
    }
    return rows;
}

std::uint64_t dataPagesFetched(const DurableStore& store) {
    const auto stats = store.poolStats();
    return stats.data.hits + stats.data.misses;
}

// Index and Scan give the same answer for every id and for unknown ids, and an
// Index findUser fetches at most one data page.
void expectPathsAgree(DurableStore& store, std::uint64_t n, std::mt19937& rng) {
    for (std::uint64_t id = 0; id < n + 2; ++id) {
        const std::uint64_t before = dataPagesFetched(store);
        auto indexUser = store.findUser(id, LookupPath::Index);
        const std::uint64_t fetched = dataPagesFetched(store) - before;
        ASSERT_TRUE(indexUser.ok()) << "Index findUser " << id << ": "
                                    << indexUser.status().message();
        EXPECT_LE(fetched, 1u) << "Index findUser " << id << " fetched " << fetched
                               << " data pages";
        auto scanUser = store.findUser(id, LookupPath::Scan);
        ASSERT_TRUE(scanUser.ok()) << "Scan findUser " << id << ": "
                                   << scanUser.status().message();
        EXPECT_EQ(indexUser.value(), scanUser.value()) << "findUser " << id;

        auto indexFriends = store.friendsOf(id, LookupPath::Index);
        auto scanFriends = store.friendsOf(id, LookupPath::Scan);
        ASSERT_TRUE(indexFriends.ok()) << indexFriends.status().message();
        ASSERT_TRUE(scanFriends.ok()) << scanFriends.status().message();
        EXPECT_EQ(indexFriends.value(), scanFriends.value()) << "friendsOf " << id;

        std::vector<std::uint64_t> asked = {n == 0 ? 0 : rng() % n, id + 1};
        if (!indexFriends.value().empty()) {
            asked.push_back(indexFriends.value().front());
        }
        for (std::uint64_t other : asked) {
            auto indexHas = store.isFriend(id, other, LookupPath::Index);
            auto scanHas = store.isFriend(id, other, LookupPath::Scan);
            ASSERT_TRUE(indexHas.ok()) << indexHas.status().message();
            ASSERT_TRUE(scanHas.ok()) << scanHas.status().message();
            EXPECT_EQ(indexHas.value(), scanHas.value()) << "isFriend " << id << " " << other;
        }
    }
}

// M-002-S2-jjoa
TEST(IndexLookup, M_002_S2_jjoa_bplx_indexAndScanLookupsAgreeOnSeededStores) {
    struct Case {
        std::uint64_t users;
        std::size_t friendships;
    };
    const Case cases[] = {{0, 0}, {1, 0}, {40, 300}, {3000, 1500}};
    std::uint32_t seed = 2200;
    for (const Case& c : cases) {
        SCOPED_TRACE("users " + std::to_string(c.users));
        TempDir dir;
        const std::string path = (dir.path() / "store.db").string();
        const std::vector<UserRow> rows = seededRows(c.users, c.friendships, seed++);
        {
            auto store = mustOpen(path);
            ASSERT_NE(store, nullptr);
            const Status replaced = store->replaceAll(rows);
            ASSERT_TRUE(replaced.ok()) << replaced.message();
            ASSERT_TRUE(store->close().ok());
        }
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(verifyOk(*store));
        std::mt19937 rng(seed);
        expectPathsAgree(*store, c.users, rng);
        ASSERT_FALSE(HasFatalFailure());
        // The Index answers also equal the rows that were written, so the
        // Scan answers, equal to them above, do too. The small stores check
        // Scan against the rows directly and every isFriend pair.
        const std::vector<UserRow> expected = normalized(rows);
        const bool small = c.users <= 40;
        EXPECT_TRUE(lookupsMatch(*store, expected, LookupPath::Index, small));
        if (small) {
            EXPECT_TRUE(lookupsMatch(*store, expected, LookupPath::Scan, true));
        }
    }
}

// M-002-S2-jjoa: a store built by single mutations, with removals, answers
// the same on both paths.
TEST(IndexLookup, M_002_S2_jjoa_bplx_indexAndScanAgreeAfterMutations) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    std::mt19937 rng(2299);
    Model model;
    for (std::uint64_t id = 0; id < 50; ++id) {
        const UserRow row{id, "m" + std::to_string(id), 1950 + id, 20000 + id, {}};
        ASSERT_TRUE(store->addUser(row).ok());
        model.addUser(row);
    }
    for (int i = 0; i < 200; ++i) {
        const std::uint64_t a = rng() % 50;
        const std::uint64_t b = rng() % 50;
        if (a == b || model.hasFriendship(a, b)) {
            continue;
        }
        ASSERT_TRUE(store->addFriendship(a, b).ok());
        model.addFriendship(a, b);
    }
    for (int i = 0; i < 40; ++i) {
        const auto pairs = model.friendships();
        const auto [a, b] = pairs[rng() % pairs.size()];
        ASSERT_TRUE(store->removeFriendship(a, b).ok());
        model.removeFriendship(a, b);
    }
    expectPathsAgree(*store, 50, rng);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(lookupsMatch(*store, model.rows(), LookupPath::Index, true));
    EXPECT_TRUE(lookupsMatch(*store, model.rows(), LookupPath::Scan, true));
}

struct Answers {
    std::vector<std::optional<UserRow>> users;
    std::vector<std::vector<std::uint64_t>> friends;
    std::vector<std::vector<bool>> isFriend;
    bool verified = false;

    bool operator==(const Answers&) const = default;
};

template <typename T>
T valueOr(Result<T> result, T fallback, const std::string& what) {
    if (!result.ok()) {
        ADD_FAILURE() << what << ": " << result.status().message();
        return fallback;
    }
    return std::move(result).value();
}

template <typename Handle>
Answers collect(Handle& handle, std::uint64_t n, LookupPath path) {
    Answers answers;
    for (std::uint64_t id = 0; id <= n; ++id) {
        answers.users.push_back(valueOr(handle.findUser(id, path),
                                        std::optional<UserRow>(UserRow{999999, "error", 0, 0, {}}),
                                        "findUser " + std::to_string(id)));
        answers.friends.push_back(valueOr(handle.friendsOf(id, path),
                                          std::vector<std::uint64_t>{999999},
                                          "friendsOf " + std::to_string(id)));
        std::vector<bool> row;
        for (std::uint64_t other = 0; other <= n; ++other) {
            row.push_back(valueOr(handle.isFriend(id, other, path), false,
                                  "isFriend " + std::to_string(id) + " " + std::to_string(other)));
        }
        answers.isFriend.push_back(row);
    }
    const Status verified = handle.verifyIndex();
    EXPECT_TRUE(verified.ok()) << verified.message();
    answers.verified = verified.ok();
    return answers;
}

Answers expectedAnswers(const std::vector<UserRow>& rows) {
    Answers answers;
    const std::uint64_t n = rows.size();
    for (std::uint64_t id = 0; id <= n; ++id) {
        std::vector<bool> row(n + 1, false);
        if (id < n) {
            answers.users.push_back(withoutFriends(rows[id]));
            answers.friends.push_back(rows[id].friends);
            for (std::uint64_t f : rows[id].friends) {
                row[f] = true;
            }
        } else {
            answers.users.push_back(std::nullopt);
            answers.friends.push_back({});
        }
        answers.isFriend.push_back(row);
    }
    answers.verified = true;
    return answers;
}

// M-002-S4-jjoa
TEST(IndexLookup, M_002_S4_jjoa_bplx_durableNetworkLookupsPassThroughToStore) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    Model model;
    Answers networkIndex;
    Answers networkScan;
    {
        auto opened = DurableNetwork::open(path);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        DurableNetwork& net = *opened.value();
        for (std::size_t i = 0; i < 12; ++i) {
            auto id = net.addUser("friend " + std::to_string(i), 1980 + i, 50000 + i);
            ASSERT_TRUE(id.ok()) << id.status().message();
            ASSERT_EQ(id.value(), i);
            model.addUser({i, "friend " + std::to_string(i), 1980 + i, 50000 + i, {}});
        }
        const std::pair<std::size_t, std::size_t> pairs[] = {
            {0, 1}, {0, 5}, {1, 2}, {3, 11}, {4, 7}, {5, 6}, {7, 10}, {8, 9}, {2, 11}};
        for (const auto& [a, b] : pairs) {
            ASSERT_TRUE(net.addFriendship(a, b).ok());
            model.addFriendship(a, b);
        }
        ASSERT_TRUE(net.removeFriendship(4, 7).ok());
        model.removeFriendship(4, 7);

        networkIndex = collect(net, 12, LookupPath::Index);
        networkScan = collect(net, 12, LookupPath::Scan);
        ASSERT_TRUE(net.close().ok());
    }

    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    const Answers storeIndex = collect(*store, 12, LookupPath::Index);
    const Answers storeScan = collect(*store, 12, LookupPath::Scan);
    EXPECT_TRUE(networkIndex == storeIndex);
    EXPECT_TRUE(networkScan == storeScan);
    const Answers expected = expectedAnswers(model.rows());
    EXPECT_TRUE(storeIndex == expected);
    EXPECT_TRUE(storeScan == expected);
}

void expectLookupsRefusedLike(DurableStore& store, const Status& refused) {
    for (LookupPath path : {LookupPath::Index, LookupPath::Scan}) {
        const char* name = graphstore::test::index::pathName(path);
        auto user = store.findUser(0, path);
        ASSERT_FALSE(user.ok()) << name;
        EXPECT_EQ(user.status().code(), refused.code()) << name;
        EXPECT_EQ(user.status().message(), refused.message()) << name;
        auto friends = store.friendsOf(0, path);
        ASSERT_FALSE(friends.ok()) << name;
        EXPECT_EQ(friends.status().code(), refused.code()) << name;
        EXPECT_EQ(friends.status().message(), refused.message()) << name;
        auto has = store.isFriend(0, 1, path);
        ASSERT_FALSE(has.ok()) << name;
        EXPECT_EQ(has.status().code(), refused.code()) << name;
        EXPECT_EQ(has.status().message(), refused.message()) << name;
    }
}

// M-002-S13-jjoa
TEST(IndexLookup, M_002_S13_jjoa_bplx_lookupsOnClosedOrPoisonedStoreReturnReadAllError) {
    {
        TempDir dir;
        const std::string path = (dir.path() / "store.db").string();
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->addUser({0, "a", 2000, 1, {}}).ok());
        ASSERT_TRUE(store->addUser({1, "b", 2001, 2, {}}).ok());
        ASSERT_TRUE(store->addFriendship(0, 1).ok());
        ASSERT_TRUE(store->close().ok());
        auto readAll = store->readAll();
        ASSERT_FALSE(readAll.ok());
        EXPECT_EQ(readAll.status().code(), StatusCode::InvalidArgument);
        EXPECT_NE(readAll.status().message().find(path + ": the store is closed"),
                  std::string::npos)
            << readAll.status().message();
        expectLookupsRefusedLike(*store, readAll.status());
    }
    {
        TempDir dir;
        const std::string path = (dir.path() / "store.db").string();
        {
            auto store = mustOpen(path);
            ASSERT_NE(store, nullptr);
            ASSERT_TRUE(store->addUser({0, "a", 2000, 1, {}}).ok());
            ASSERT_TRUE(store->close().ok());
        }
        DurableOptions options;
        options.crashPoint = CrashPoint::OpAfterWalSync;
        auto store = mustOpen(path, options);
        ASSERT_NE(store, nullptr);
        const Status crashed = store->addUser({1, "b", 2001, 2, {}});
        ASSERT_TRUE(namesCrash(crashed, "OpAfterWalSync")) << crashed.message();
        auto readAll = store->readAll();
        ASSERT_FALSE(readAll.ok());
        EXPECT_EQ(readAll.status().code(), StatusCode::IoError);
        expectLookupsRefusedLike(*store, readAll.status());
    }
}

}  // namespace
