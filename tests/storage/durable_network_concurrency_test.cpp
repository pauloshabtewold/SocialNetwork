#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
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
using graphstore::test::TempDir;

constexpr std::size_t kThreads = 4;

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

std::unique_ptr<DurableNetwork> mustOpen(const std::string& path) {
    auto opened = DurableNetwork::open(path);
    if (!opened.ok()) {
        ADD_FAILURE() << "DurableNetwork::open(" << path << "): " << opened.status().message();
        return nullptr;
    }
    return std::move(opened).value();
}

// Keeps the first failure message seen by any thread; later ones are counted.
class Failures {
public:
    void add(const std::string& message) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (count_ == 0) {
            first_ = message;
        }
        ++count_;
    }
    std::size_t count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return count_;
    }
    std::string first() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return first_;
    }

private:
    mutable std::mutex mutex_;
    std::size_t count_ = 0;
    std::string first_;
};

// Spins until go is set; main sets it right after starting every thread.
void awaitStart(const std::atomic<bool>& go) {
    while (!go.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

// post: true when groups holds every id 0..expected-1 exactly once and no
//       other id
bool isPartitionOf(const std::vector<std::vector<std::size_t>>& groups, std::size_t expected) {
    std::vector<std::size_t> all;
    for (const auto& group : groups) {
        all.insert(all.end(), group.begin(), group.end());
    }
    std::sort(all.begin(), all.end());
    if (all.size() != expected) {
        return false;
    }
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all[i] != i) {
            return false;
        }
    }
    return true;
}

std::size_t groupsTotal(const std::vector<std::vector<std::size_t>>& groups) {
    std::size_t total = 0;
    for (const auto& group : groups) {
        total += group.size();
    }
    return total;
}

// count users named prefix + id; user i is friends with i-1 and i+1 within
// each block of ringSize consecutive ids.
Network ringNetwork(std::size_t count, std::size_t ringSize, const std::string& prefix) {
    Network network;
    for (std::size_t id = 0; id < count; ++id) {
        const std::size_t base = id - id % ringSize;
        const std::size_t next = base + (id - base + 1) % ringSize;
        const std::size_t prev = base + (id - base + ringSize - 1) % ringSize;
        std::vector<std::size_t> friends{next, prev};
        std::sort(friends.begin(), friends.end());
        friends.erase(std::unique(friends.begin(), friends.end()), friends.end());
        EXPECT_EQ(network.addUser(std::make_unique<User>(id, prefix + std::to_string(id),
                                                         1970 + id % 30, 30000 + id, friends)),
                  0);
    }
    return network;
}

TEST(DurableNetworkConcurrency, M_002_S1_dsru_fourThreadsAddUserGetDistinctIdsAndReopenMatches) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    constexpr std::size_t kPerThread = 50;

    // given[t] holds (id, name) for every addUser thread t got back Ok.
    std::vector<std::vector<std::pair<std::size_t, std::string>>> given(kThreads);
    Failures failures;
    {
        std::unique_ptr<DurableNetwork> store = mustOpen(path);
        ASSERT_NE(store, nullptr);

        std::atomic<bool> go{false};
        std::vector<std::thread> threads;
        for (std::size_t t = 0; t < kThreads; ++t) {
            threads.emplace_back([&, t] {
                awaitStart(go);
                for (std::size_t i = 0; i < kPerThread; ++i) {
                    const std::string name = "t" + std::to_string(t) + "-u" + std::to_string(i);
                    auto id = store->addUser(name, 1950 + i, 10000 + t);
                    if (!id.ok()) {
                        failures.add("addUser(" + name + "): " + id.status().message());
                        continue;
                    }
                    given[t].emplace_back(id.value(), name);
                }
            });
        }
        go.store(true, std::memory_order_release);
        for (std::thread& thread : threads) {
            thread.join();
        }

        EXPECT_EQ(failures.count(), 0u) << failures.first();
        std::set<std::size_t> ids;
        std::size_t returned = 0;
        for (const auto& perThread : given) {
            returned += perThread.size();
            for (const auto& [id, name] : perThread) {
                ids.insert(id);
            }
        }
        EXPECT_EQ(returned, 200u);
        ASSERT_EQ(ids.size(), 200u) << "addUser returned a duplicate id";
        EXPECT_EQ(*ids.begin(), 0u);
        EXPECT_EQ(*ids.rbegin(), 199u);
        EXPECT_EQ(store->network().numUsers(), 200u);

        const auto closed = store->close();
        ASSERT_TRUE(closed.ok()) << closed.message();
    }

    std::unique_ptr<DurableNetwork> reopened = mustOpen(path);
    ASSERT_NE(reopened, nullptr);
    ASSERT_EQ(reopened->network().numUsers(), 200u);
    for (std::size_t t = 0; t < kThreads; ++t) {
        for (const auto& [id, name] : given[t]) {
            User* user = reopened->network().getUser(id);
            ASSERT_NE(user, nullptr) << "id " << id;
            EXPECT_EQ(user->getName(), name) << "id " << id;
            EXPECT_EQ(user->getZip(), 10000 + t) << "id " << id;
        }
    }
}

TEST(DurableNetworkConcurrency,
     M_002_S2_dsru_writersOnDisjointPairsWhileQueriesReturnIdsBelowNumUsersAndReopenEquals) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    constexpr std::size_t kUsers = 20;
    constexpr std::size_t kWriterOps = 120;
    constexpr std::size_t kQueryRounds = 40;

    std::unique_ptr<DurableNetwork> store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    for (std::size_t i = 0; i < kUsers; ++i) {
        auto id = store->addUser("user " + std::to_string(i), 1980 + i, 20000 + i);
        ASSERT_TRUE(id.ok()) << id.status().message();
        ASSERT_EQ(id.value(), i);
    }
    // The chain i - i+1 is never touched by the writers, so the graph stays
    // one connected group and every shortestPath has an answer.
    for (std::size_t i = 0; i + 1 < kUsers; ++i) {
        const auto linked = store->addFriendship(i, i + 1);
        ASSERT_TRUE(linked.ok()) << linked.message();
    }

    // Writer w owns the non-chain pairs (a, b) with (a + b) mod 2 == w.
    std::vector<std::vector<std::pair<std::size_t, std::size_t>>> pairs(2);
    for (std::size_t a = 0; a < kUsers; ++a) {
        for (std::size_t b = a + 2; b < kUsers; ++b) {
            pairs[(a + b) % 2].emplace_back(a, b);
        }
    }
    // linked[w] is writer w's record of which of its pairs are friends.
    std::vector<std::set<std::pair<std::size_t, std::size_t>>> linked(2);

    Failures failures;
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (std::size_t w = 0; w < 2; ++w) {
        threads.emplace_back([&, w] {
            awaitStart(go);
            const auto& mine = pairs[w];
            for (std::size_t op = 0; op < kWriterOps; ++op) {
                // Stride 7 walks the pair list so later rounds remove what
                // earlier rounds added.
                const auto pair = mine[(op * 7) % mine.size()];
                const bool isLinked = linked[w].count(pair) != 0;
                const auto status = isLinked ? store->removeFriendship(pair.first, pair.second)
                                             : store->addFriendship(pair.first, pair.second);
                if (!status.ok()) {
                    failures.add("writer " + std::to_string(w) + " (" + std::to_string(pair.first) +
                                 ", " + std::to_string(pair.second) + "): " + status.message());
                    continue;
                }
                if (isLinked) {
                    linked[w].erase(pair);
                } else {
                    linked[w].insert(pair);
                }
            }
        });
    }
    for (std::size_t r = 0; r < kThreads; ++r) {
        threads.emplace_back([&, r] {
            awaitStart(go);
            for (std::size_t round = 0; round < kQueryRounds; ++round) {
                const std::size_t from = (r * 5 + round) % kUsers;
                const std::size_t to = (from + 1 + round % (kUsers - 1)) % kUsers;
                const std::string where =
                    "reader " + std::to_string(r) + " round " + std::to_string(round) + ": ";

                const std::vector<std::size_t> path = store->shortestPath(from, to);
                std::size_t users = store->numUsers();
                if (users != kUsers) {
                    failures.add(where + "numUsers " + std::to_string(users));
                }
                if (path.empty() || path.front() != from || path.back() != to) {
                    failures.add(where + "shortestPath(" + std::to_string(from) + ", " +
                                 std::to_string(to) + ") has " + std::to_string(path.size()) +
                                 " ids or wrong ends");
                }
                for (std::size_t id : path) {
                    if (id >= users) {
                        failures.add(where + "shortestPath id " + std::to_string(id));
                    }
                }

                std::size_t found = 0;
                const std::vector<std::size_t> near = store->distanceUser(from, found, 1);
                users = store->numUsers();
                if (near.empty() || found >= users) {
                    failures.add(where + "distanceUser(" + std::to_string(from) +
                                 ", 1) found " + std::to_string(found) + " with " +
                                 std::to_string(near.size()) + " ids");
                }
                for (std::size_t id : near) {
                    if (id >= users) {
                        failures.add(where + "distanceUser id " + std::to_string(id));
                    }
                }

                std::size_t score = 0;
                const std::vector<std::size_t> suggested = store->suggestFriends(from, score);
                users = store->numUsers();
                for (std::size_t id : suggested) {
                    if (id >= users) {
                        failures.add(where + "suggestFriends id " + std::to_string(id));
                    }
                }

                const std::vector<std::vector<std::size_t>> parts = store->groups();
                users = store->numUsers();
                if (!isPartitionOf(parts, kUsers)) {
                    failures.add(where + "groups holds " + std::to_string(groupsTotal(parts)) +
                                 " ids, not a partition of 20");
                }
                for (const auto& group : parts) {
                    for (std::size_t id : group) {
                        if (id >= users) {
                            failures.add(where + "groups id " + std::to_string(id));
                        }
                    }
                }
            }
        });
    }
    go.store(true, std::memory_order_release);
    for (std::thread& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(failures.count(), 0u) << failures.first();

    // The expected graph: the chain plus what each writer left linked.
    std::vector<std::vector<std::size_t>> friends(kUsers);
    for (std::size_t i = 0; i + 1 < kUsers; ++i) {
        friends[i].push_back(i + 1);
        friends[i + 1].push_back(i);
    }
    for (const auto& perWriter : linked) {
        for (const auto& [a, b] : perWriter) {
            friends[a].push_back(b);
            friends[b].push_back(a);
        }
    }
    std::vector<UserSnapshot> expected;
    for (std::size_t i = 0; i < kUsers; ++i) {
        std::sort(friends[i].begin(), friends[i].end());
        expected.push_back({i, "user " + std::to_string(i), 1980 + i, 20000 + i, friends[i]});
    }

    const std::vector<UserSnapshot> inMemory = snapshot(store->network());
    EXPECT_EQ(inMemory, expected);
    const auto closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();

    std::unique_ptr<DurableNetwork> reopened = mustOpen(path);
    ASSERT_NE(reopened, nullptr);
    EXPECT_EQ(snapshot(reopened->network()), inMemory);
}

TEST(DurableNetworkConcurrency, M_002_S4_dsru_replaceWith30To60WhileGroupsLoopSeesOnly30Or60) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    constexpr std::size_t kGroupsRounds = 150;

    std::unique_ptr<DurableNetwork> store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    const auto first = store->replaceWith(ringNetwork(30, 30, "small "));
    ASSERT_TRUE(first.ok()) << first.message();
    ASSERT_EQ(store->network().numUsers(), 30u);

    Network sixty = ringNetwork(60, 30, "large ");
    Failures failures;
    std::atomic<std::size_t> saw30{0};
    std::atomic<std::size_t> saw60{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (std::size_t r = 0; r < kThreads; ++r) {
        threads.emplace_back([&, r] {
            awaitStart(go);
            for (std::size_t round = 0; round < kGroupsRounds; ++round) {
                const std::vector<std::vector<std::size_t>> parts = store->groups();
                if (isPartitionOf(parts, 30)) {
                    saw30.fetch_add(1);
                } else if (isPartitionOf(parts, 60)) {
                    saw60.fetch_add(1);
                } else {
                    failures.add("reader " + std::to_string(r) + " round " +
                                 std::to_string(round) + ": groups holds " +
                                 std::to_string(groupsTotal(parts)) +
                                 " ids, not a partition of 30 or 60");
                }
            }
        });
    }
    threads.emplace_back([&] {
        awaitStart(go);
        const auto replaced = store->replaceWith(std::move(sixty));
        if (!replaced.ok()) {
            failures.add("replaceWith(60 users): " + replaced.message());
        }
    });
    go.store(true, std::memory_order_release);
    for (std::thread& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(failures.count(), 0u) << failures.first();
    EXPECT_EQ(saw30.load() + saw60.load(), kThreads * kGroupsRounds);
    EXPECT_TRUE(isPartitionOf(store->groups(), 60));
    EXPECT_EQ(store->network().numUsers(), 60u);
}

TEST(DurableNetworkConcurrency,
     M_002_S6_dsru_fourThreadsAddFriendshipUnknownIdGetInvalidArgumentAndStateUnchanged) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    constexpr std::size_t kCallsPerThread = 25;

    std::unique_ptr<DurableNetwork> store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    for (std::size_t i = 0; i < 3; ++i) {
        auto id = store->addUser("user " + std::to_string(i), 1990 + i, 40000 + i);
        ASSERT_TRUE(id.ok()) << id.status().message();
        ASSERT_EQ(id.value(), i);
    }
    ASSERT_TRUE(store->addFriendship(0, 1).ok());
    ASSERT_TRUE(store->addFriendship(1, 2).ok());

    const std::vector<UserSnapshot> expected{
        {0, "user 0", 1990, 40000, {1}},
        {1, "user 1", 1991, 40001, {0, 2}},
        {2, "user 2", 1992, 40002, {1}},
    };
    ASSERT_EQ(snapshot(store->network()), expected);

    Failures failures;
    std::atomic<std::size_t> invalid{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            awaitStart(go);
            for (std::size_t call = 0; call < kCallsPerThread; ++call) {
                const auto status = store->addFriendship(0, 999999);
                if (status.code() == StatusCode::InvalidArgument) {
                    invalid.fetch_add(1);
                } else {
                    failures.add("thread " + std::to_string(t) + " call " +
                                 std::to_string(call) + ": addFriendship(0, 999999) gave " +
                                 (status.ok() ? std::string("Ok") : status.message()));
                }
            }
        });
    }
    go.store(true, std::memory_order_release);
    for (std::thread& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(failures.count(), 0u) << failures.first();
    EXPECT_EQ(invalid.load(), 100u);
    EXPECT_EQ(snapshot(store->network()), expected);

    const std::vector<std::vector<std::uint64_t>> storedFriends{{1}, {0, 2}, {1}};
    for (std::size_t id = 0; id < 3; ++id) {
        auto stored = store->friendsOf(id);
        ASSERT_TRUE(stored.ok()) << stored.status().message();
        std::vector<std::uint64_t> sorted = stored.value();
        std::sort(sorted.begin(), sorted.end());
        EXPECT_EQ(sorted, storedFriends[id]) << "store friends of " << id;
    }
    auto missing = store->findUser(3);
    ASSERT_TRUE(missing.ok()) << missing.status().message();
    EXPECT_FALSE(missing.value().has_value());

    const auto closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
    std::unique_ptr<DurableNetwork> reopened = mustOpen(path);
    ASSERT_NE(reopened, nullptr);
    EXPECT_EQ(snapshot(reopened->network()), expected);
}

}  // namespace
