#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "incomingPost.h"
#include "network.h"
#include "post.h"
#include "support/graph_fixture.h"
#include "user.h"

namespace {

using graphstore::test::adjacencyOf;
using graphstore::test::Adjacency;
using graphstore::test::dataPath;
using graphstore::test::loadNetwork;
using graphstore::test::randomGraph;
using graphstore::test::referenceBfsDistance;
using graphstore::test::TempDir;
using graphstore::test::writeUsersFile;

constexpr std::uint32_t kSeeds[] = {1u, 2u, 3u, 5u, 8u, 13u, 21u, 34u, 55u, 89u};
constexpr double kEdgeProbabilities[] = {0.0, 0.02, 0.05, 0.1, 0.3};
constexpr std::size_t kUserCounts[] = {1u, 7u, 40u};

// Design constant of Network::randomReactorIds (network.cpp kMaxReactionsPerKind).
constexpr std::size_t kReactionCap = 20;

std::vector<std::string> namesFor(std::size_t users) {
    std::vector<std::string> names;
    for (std::size_t id = 0; id < users; ++id) {
        names.push_back("User " + std::to_string(id));
    }
    return names;
}

void writeText(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    ASSERT_TRUE(out) << "cannot open " << path;
    out << text;
}

// Number of connected components of adjacency, counted with referenceBfsDistance.
std::size_t referenceComponentCount(const Adjacency& adjacency) {
    std::vector<bool> seen(adjacency.size(), false);
    std::size_t count = 0;
    for (std::size_t start = 0; start < adjacency.size(); ++start) {
        if (seen[start]) {
            continue;
        }
        ++count;
        for (std::size_t other = start; other < adjacency.size(); ++other) {
            if (referenceBfsDistance(adjacency, start, other).has_value()) {
                seen[other] = true;
            }
        }
    }
    return count;
}

// M-001-S3-yrcj keep: on seeded random graphs (p = 0.0 included) every component of groups() is connected and the component count equals the reference BFS count
TEST(GraphStrength, M_001_S3_yrcj_groupsComponentsConnectedAndCountMatchesReference) {
    for (std::uint32_t seed : kSeeds) {
        for (double p : kEdgeProbabilities) {
            for (std::size_t users : kUserCounts) {
                SCOPED_TRACE("seed=" + std::to_string(seed) + " p=" + std::to_string(p) +
                             " users=" + std::to_string(users));
                const auto edges = randomGraph(seed, users, p);
                const Adjacency adjacency = adjacencyOf(users, edges);
                TempDir dir;
                const auto path = dir.path() / "users.txt";
                writeUsersFile(path, namesFor(users), edges);
                auto network = loadNetwork(path.string());
                ASSERT_EQ(network->numUsers(), users);

                const auto components = network->groups();
                const std::size_t expectedCount = referenceComponentCount(adjacency);
                EXPECT_EQ(components.size(), expectedCount);
                if (p == 0.0) {
                    EXPECT_EQ(components.size(), users) << "no edges: every user is alone";
                }

                std::vector<bool> listed(users, false);
                for (std::size_t k = 0; k < components.size(); ++k) {
                    ASSERT_FALSE(components[k].empty()) << "component " << k << " is empty";
                    const std::size_t first = components[k].front();
                    for (std::size_t id : components[k]) {
                        ASSERT_LT(id, users);
                        EXPECT_FALSE(listed[id]) << "id " << id << " listed twice";
                        listed[id] = true;
                        EXPECT_TRUE(referenceBfsDistance(adjacency, first, id).has_value())
                            << "id " << id << " is not reachable from " << first
                            << " in component " << k;
                    }
                }
                EXPECT_EQ(std::count(listed.begin(), listed.end(), true),
                          static_cast<std::ptrdiff_t>(users));
            }
        }
    }
}

// Plain posts file: count, then per post id, message, owner id, likes.
std::string plainPostsText(std::size_t count, std::size_t owners) {
    std::string text = std::to_string(count) + "\n";
    for (std::size_t id = 0; id < count; ++id) {
        text += std::to_string(id) + "\npost " + std::to_string(id) + "\n" +
                std::to_string(id % owners) + "\n0\n";
    }
    return text;
}

// M-003-S6-yrcj normal: with more users than the cap, seeded reactions are non-empty for every kind, never exceed 20 per kind, and reach the cap
TEST(GraphStrength, M_003_S6_yrcj_reactionsNonEmptyAndCappedPerKind) {
    constexpr std::size_t kUsers = 50;
    constexpr std::size_t kPosts = 200;
    TempDir dir;
    const auto usersPath = dir.path() / "users.txt";
    const auto postsPath = dir.path() / "posts.txt";
    writeUsersFile(usersPath, namesFor(kUsers), {});
    writeText(postsPath, plainPostsText(kPosts, kUsers));

    for (std::uint32_t seed : {1u, 7u, 99u, 20261225u}) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        Network network;
        network.setRandomSeed(seed);
        std::ostringstream diag;
        ASSERT_EQ(network.readUsers(usersPath.string().c_str(), diag), 0) << diag.str();
        ASSERT_EQ(network.readPosts(postsPath.string().c_str(), diag), 0) << diag.str();

        std::size_t nonEmpty[3] = {0, 0, 0};
        std::size_t largest = 0;
        std::size_t seen = 0;
        for (std::size_t id = 0; id < kUsers; ++id) {
            for (Post* post : network.displayPosts(network.getUser(id)->getName(), kPosts, false)) {
                ++seen;
                const std::vector<std::size_t>* lists[] = {&post->getUsersWhoLaughed(),
                                                           &post->getUsersWhoLoved(),
                                                           &post->getUsersWhoHated()};
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto& list = *lists[k];
                    EXPECT_LE(list.size(), kReactionCap) << "post " << post->getId() << " kind " << k;
                    EXPECT_EQ(std::set<std::size_t>(list.begin(), list.end()).size(), list.size());
                    for (std::size_t reactor : list) {
                        EXPECT_LT(reactor, kUsers);
                    }
                    if (!list.empty()) {
                        ++nonEmpty[k];
                    }
                    largest = std::max(largest, list.size());
                }
            }
        }
        ASSERT_EQ(seen, kPosts);
        EXPECT_GT(nonEmpty[0], 0u) << "every laughed list is empty";
        EXPECT_GT(nonEmpty[1], 0u) << "every loved list is empty";
        EXPECT_GT(nonEmpty[2], 0u) << "every hated list is empty";
        EXPECT_EQ(largest, kReactionCap) << "no list reached the per-kind cap";
    }
}

// M-003-S7-yrcj error: addUser rejects a null user and a user whose id is not its position, and adds nothing
TEST(GraphStrength, M_003_S7_yrcj_addUserRejectsNullAndMismatchedId) {
    Network network;
    EXPECT_EQ(network.addUser(nullptr), -1);
    EXPECT_EQ(network.addUser(std::make_unique<User>(5, "Off By Five", 1990, 10000,
                                                     std::vector<std::size_t>{9})),
              -1);
    EXPECT_EQ(network.numUsers(), 0u);
    EXPECT_EQ(network.getUser(5), nullptr);
    EXPECT_TRUE(network.groups().empty());
    EXPECT_TRUE(network.shortestPath(0, 0).empty());

    EXPECT_EQ(network.addUser(std::make_unique<User>(0, "First", 1990, 10000,
                                                     std::vector<std::size_t>{})),
              0);
    EXPECT_EQ(network.addUser(std::make_unique<User>(0, "Duplicate Zero", 1990, 10001,
                                                     std::vector<std::size_t>{})),
              -1);
    ASSERT_EQ(network.numUsers(), 1u);
    EXPECT_EQ(network.getUser(0)->getName(), "First");
}

// M-003-S7-yrcj edge: friend ids naming no user (from addUser or addFriend) are skipped by shortestPath, groups and suggestFriends
TEST(GraphStrength, M_003_S7_yrcj_queriesSkipFriendIdsBeyondNumUsers) {
    Network network;
    ASSERT_EQ(network.addUser(std::make_unique<User>(0, "Ada", 1990, 10000,
                                                     std::vector<std::size_t>{1, 9})),
              0);
    ASSERT_EQ(network.addUser(std::make_unique<User>(1, "Bram", 1990, 10001,
                                                     std::vector<std::size_t>{0})),
              0);
    network.getUser(1)->addFriend(42);

    EXPECT_EQ(network.shortestPath(0, 1), (std::vector<std::size_t>{0, 1}));
    EXPECT_EQ(network.shortestPath(1, 0), (std::vector<std::size_t>{1, 0}));
    const auto components = network.groups();
    ASSERT_EQ(components.size(), 1u);
    std::vector<std::size_t> members = components[0];
    std::sort(members.begin(), members.end());
    EXPECT_EQ(members, (std::vector<std::size_t>{0, 1}));
    std::size_t score = 0;
    EXPECT_TRUE(network.suggestFriends(0, score).empty());
    std::size_t to = 0;
    EXPECT_EQ(network.distanceUser(0, to, 1), (std::vector<std::size_t>{0, 1}));
    EXPECT_EQ(to, 1u);
}

// M-003-S11-yrcj edge: every readUsers failure writes exactly one located diag line
TEST(GraphStrength, M_003_S11_yrcj_readUsersFailuresWriteOneDiagLine) {
    TempDir dir;
    {
        const std::string missing = (dir.path() / "missing_users.txt").string();
        Network network;
        std::ostringstream diag;
        EXPECT_EQ(network.readUsers(missing.c_str(), diag), -1);
        EXPECT_EQ(diag.str(), missing + ": cannot open file\n");
        EXPECT_EQ(network.numUsers(), 0u);
    }
    {
        const std::string empty = (dir.path() / "empty_users.txt").string();
        writeText(empty, "");
        Network network;
        std::ostringstream diag;
        EXPECT_EQ(network.readUsers(empty.c_str(), diag), -1);
        EXPECT_EQ(diag.str(), empty + ":1: missing count line\n");
    }
    {
        // Count 3 but one full record and half of a second: the file ends after line 9.
        const std::string truncated = (dir.path() / "truncated_users.txt").string();
        writeText(truncated, "3\n0:\nAda\n1990\n10000\n\n1:\nBram\n1990\n");
        Network network;
        std::ostringstream diag;
        EXPECT_EQ(network.readUsers(truncated.c_str(), diag), -1);
        EXPECT_EQ(diag.str(), truncated + ":10: truncated user record\n");
        ASSERT_EQ(network.numUsers(), 1u);
        EXPECT_EQ(network.getUser(0)->getName(), "Ada");
    }
}

// M-003-S11-yrcj edge: every readPosts failure writes exactly one located diag line
TEST(GraphStrength, M_003_S11_yrcj_readPostsFailuresWriteOneDiagLine) {
    TempDir dir;
    const auto usersPath = dir.path() / "users.txt";
    writeUsersFile(usersPath, {"Ada Quill", "Bram Ostler"}, {{0, 1}});
    {
        const std::string missing = (dir.path() / "missing_posts.txt").string();
        auto network = loadNetwork(usersPath.string());
        std::ostringstream diag;
        EXPECT_EQ(network->readPosts(missing.c_str(), diag), -1);
        EXPECT_EQ(diag.str(), missing + ": cannot open file\n");
    }
    {
        const std::string empty = (dir.path() / "empty_posts.txt").string();
        writeText(empty, "");
        auto network = loadNetwork(usersPath.string());
        std::ostringstream diag;
        EXPECT_EQ(network->readPosts(empty.c_str(), diag), -1);
        EXPECT_EQ(diag.str(), empty + ":1: missing count line\n");
    }
    {
        // Count 2: post 0 is whole, post 1 ends after its message on line 7.
        const std::string truncated = (dir.path() / "truncated_posts.txt").string();
        writeText(truncated, "2\n0\nhello\n0\n1\n1\nsecond\n");
        auto network = loadNetwork(usersPath.string());
        std::ostringstream diag;
        EXPECT_EQ(network->readPosts(truncated.c_str(), diag), -1);
        EXPECT_EQ(diag.str(), truncated + ":8: truncated post record\n");
        const auto wall = network->displayPosts("Ada Quill", 10, false);
        ASSERT_EQ(wall.size(), 1u);
        EXPECT_EQ(wall[0]->getId(), 0u);
    }
}

// M-003-S8-yrcj error: an incoming post with an unknown access type loads as private, writes one diag line and fails the load
TEST(GraphStrength, M_003_S8_yrcj_unknownAccessTypeFailsLoadWithOneDiagLine) {
    TempDir dir;
    const auto usersPath = dir.path() / "users.txt";
    writeUsersFile(usersPath, {"Ada Quill", "Bram Ostler"}, {{0, 1}});
    const std::string postsPath = (dir.path() / "posts.txt").string();
    writeText(postsPath, "1\n0\nhi there\n0\n3\nprotected\nBram Ostler\n");

    auto network = loadNetwork(usersPath.string());
    std::ostringstream diag;
    EXPECT_EQ(network->readPosts(postsPath.c_str(), diag), -1);
    EXPECT_EQ(diag.str(),
              postsPath + ":6: unknown access type \"protected\" for post id 0\n");
    const auto wall = network->displayPosts("Ada Quill", 10, false);
    ASSERT_EQ(wall.size(), 1u);
    auto* incoming = dynamic_cast<IncomingPost*>(wall[0]);
    ASSERT_NE(incoming, nullptr);
    EXPECT_FALSE(incoming->isPublic());
    EXPECT_EQ(network->displayPosts("Bram Ostler", 10, false).size(), 1u);
}

// M-003-S8-yrcj keep: a load with no problem returns 0 and writes no diag line
TEST(GraphStrength, M_003_S8_yrcj_cleanLoadWritesNoDiag) {
    std::ostringstream diag;
    Network network;
    EXPECT_EQ(network.readUsers(dataPath("small_users.txt").c_str(), diag), 0);
    EXPECT_EQ(network.readPosts(dataPath("small_posts.txt").c_str(), diag), 0);
    EXPECT_EQ(diag.str(), "");
}

}  // namespace
