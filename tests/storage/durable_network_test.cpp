#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "db/durable_network.h"
#include "network.h"
#include "storage/status.h"
#include "support/graph_fixture.h"
#include "user.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::storage::StatusCode;
using graphstore::test::dataPath;
using graphstore::test::TempDir;

// One user as the test sees it, with the friend list sorted so two snapshots
// compare friend sets.
struct UserSnapshot {
    std::size_t id;
    std::string name;
    std::size_t year;
    std::size_t zip;
    std::vector<std::size_t> friends;

    bool operator==(const UserSnapshot&) const = default;
};

std::vector<UserSnapshot> snapshot(Network& network) {
    std::vector<UserSnapshot> users;
    for (std::size_t id = 0; id < network.numUsers(); ++id) {
        User* user = network.getUser(id);
        std::vector<std::size_t> friends = user->getFriends();
        std::sort(friends.begin(), friends.end());
        users.push_back({user->getId(), user->getName(), user->getYear(), user->getZip(), friends});
    }
    return users;
}

// The same as snapshot but keeps each friend list in its stored order, so a
// change in order is seen too.
std::vector<UserSnapshot> rawSnapshot(Network& network) {
    std::vector<UserSnapshot> users;
    for (std::size_t id = 0; id < network.numUsers(); ++id) {
        User* user = network.getUser(id);
        users.push_back(
            {user->getId(), user->getName(), user->getYear(), user->getZip(), user->getFriends()});
    }
    return users;
}

std::unique_ptr<DurableNetwork> mustOpen(const std::string& path) {
    auto opened = DurableNetwork::open(path);
    if (!opened.ok()) {
        ADD_FAILURE() << "DurableNetwork::open(" << path << "): " << opened.status().message();
        return nullptr;
    }
    return std::move(opened).value();
}

TEST(DurableNetwork, M_003_S1_rzxd_seededWorkloadReopensToSameNetwork) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();

    std::vector<UserSnapshot> expected;
    std::set<std::pair<std::size_t, std::size_t>> friendships;  // (smaller, larger)
    {
        std::unique_ptr<DurableNetwork> store = mustOpen(path);
        ASSERT_NE(store, nullptr);

        std::mt19937 rng(20261225);
        for (std::size_t i = 0; i < 200; ++i) {
            std::string name = "user " + std::to_string(i) + std::string(rng() % 30, 'q');
            const std::size_t year = 1940 + rng() % 70;
            const std::size_t zip = 10000 + rng() % 89999;
            auto id = store->addUser(name, year, zip);
            ASSERT_TRUE(id.ok()) << "addUser " << i << ": " << id.status().message();
            ASSERT_EQ(id.value(), i);
            expected.push_back({i, name, year, zip, {}});
        }

        std::size_t added = 0;
        while (added < 600) {
            std::size_t a = rng() % 200;
            std::size_t b = rng() % 200;
            if (a == b) {
                continue;
            }
            const auto key = std::make_pair(std::min(a, b), std::max(a, b));
            if (friendships.count(key) != 0) {
                continue;
            }
            const auto status = store->addFriendship(a, b);
            ASSERT_TRUE(status.ok()) << "addFriendship " << a << " " << b << ": "
                                     << status.message();
            friendships.insert(key);
            ++added;
        }

        for (std::size_t removed = 0; removed < 150; ++removed) {
            auto it = friendships.begin();
            std::advance(it, static_cast<std::ptrdiff_t>(rng() % friendships.size()));
            const auto [a, b] = *it;
            // Alternate the argument order so both directions are exercised.
            const auto status =
                removed % 2 == 0 ? store->removeFriendship(a, b) : store->removeFriendship(b, a);
            ASSERT_TRUE(status.ok()) << "removeFriendship " << a << " " << b << ": "
                                     << status.message();
            friendships.erase(it);
        }

        const auto closed = store->close();
        ASSERT_TRUE(closed.ok()) << closed.message();
    }
    ASSERT_EQ(friendships.size(), 450u);

    for (const auto& [a, b] : friendships) {
        expected[a].friends.push_back(b);
        expected[b].friends.push_back(a);
    }
    for (UserSnapshot& user : expected) {
        std::sort(user.friends.begin(), user.friends.end());
    }

    std::unique_ptr<DurableNetwork> reopened = mustOpen(path);
    ASSERT_NE(reopened, nullptr);
    ASSERT_EQ(reopened->network().numUsers(), 200u);
    const std::vector<UserSnapshot> actual = snapshot(reopened->network());
    for (std::size_t id = 0; id < 200; ++id) {
        EXPECT_EQ(actual[id], expected[id]) << "user " << id;
    }
}

TEST(DurableNetwork, M_003_S2_rzxd_replaceWithSmallUsersReopensToSameUsers) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();

    Network reference;
    ASSERT_EQ(reference.readUsers(dataPath("small_users.txt").c_str()), 0);
    ASSERT_EQ(reference.numUsers(), 9u);
    const std::vector<UserSnapshot> expected = snapshot(reference);

    {
        Network source;
        ASSERT_EQ(source.readUsers(dataPath("small_users.txt").c_str()), 0);
        std::unique_ptr<DurableNetwork> store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        const auto replaced = store->replaceWith(std::move(source));
        ASSERT_TRUE(replaced.ok()) << replaced.message();
        EXPECT_EQ(snapshot(store->network()), expected);
        const auto closed = store->close();
        ASSERT_TRUE(closed.ok()) << closed.message();
    }

    std::unique_ptr<DurableNetwork> reopened = mustOpen(path);
    ASSERT_NE(reopened, nullptr);
    ASSERT_EQ(reopened->network().numUsers(), 9u);
    EXPECT_EQ(snapshot(reopened->network()), expected);
    // Spot values from tests/data/small_users.txt itself.
    EXPECT_EQ(reopened->network().getUser(0)->getName(), "Ada Quill");
    EXPECT_EQ(reopened->network().getUser(2)->getYear(), 1992u);
    EXPECT_EQ(reopened->network().getUser(5)->getZip(), 98101u);
    EXPECT_EQ(snapshot(reopened->network())[2].friends, (std::vector<std::size_t>{0, 3, 4}));
}

TEST(DurableNetwork, M_003_S3_rzxd_unknownFriendIdIsRejectedAndNetworkUnchanged) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();

    std::unique_ptr<DurableNetwork> store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    for (std::size_t i = 0; i < 3; ++i) {
        auto id = store->addUser("user " + std::to_string(i), 1980 + i, 20000 + i);
        ASSERT_TRUE(id.ok()) << id.status().message();
        ASSERT_EQ(id.value(), i);
    }
    const auto linked = store->addFriendship(0, 1);
    ASSERT_TRUE(linked.ok()) << linked.message();

    const std::vector<UserSnapshot> before = rawSnapshot(store->network());
    ASSERT_EQ(before.size(), 3u);
    ASSERT_EQ(before[0].friends, (std::vector<std::size_t>{1}));
    ASSERT_EQ(before[1].friends, (std::vector<std::size_t>{0}));
    ASSERT_TRUE(before[2].friends.empty());

    const auto unknownSecond = store->addFriendship(2, 3);
    EXPECT_EQ(unknownSecond.code(), StatusCode::InvalidArgument) << unknownSecond.message();
    EXPECT_EQ(rawSnapshot(store->network()), before);

    const auto unknownFirst = store->addFriendship(99, 0);
    EXPECT_EQ(unknownFirst.code(), StatusCode::InvalidArgument) << unknownFirst.message();
    EXPECT_EQ(rawSnapshot(store->network()), before);
    EXPECT_EQ(store->network().numUsers(), 3u);
}

}  // namespace
