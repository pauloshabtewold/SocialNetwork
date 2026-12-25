#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "incomingPost.h"
#include "network.h"
#include "post.h"
#include "support/graph_fixture.h"
#include "user.h"

namespace {

using graphstore::test::dataPath;
using graphstore::test::loadNetwork;
using graphstore::test::TempDir;
using graphstore::test::writeUsersFile;

constexpr std::size_t kNoId = static_cast<std::size_t>(-1);

// tests/data/small_users.txt:
//   component A: 0 Ada Quill, 1 Bram Ostler, 2 Cora Vint, 3 Dov Marsh, 4 Elin Rook, 5 Fenn Galt
//                edges 0-1 0-2 1-3 2-3 2-4 4-5
//   component B: 6 Gil Toms, 7 Hana Pell; edge 6-7
//   isolated:    8 Ivo Sarn
class SmallGraph : public ::testing::Test {
protected:
    void SetUp() override {
        network = loadNetwork(dataPath("small_users.txt"));
        ASSERT_EQ(network->numUsers(), 9u);
    }

    std::vector<std::size_t> friendsOf(std::size_t id) { return network->getUser(id)->getFriends(); }

    std::vector<std::vector<std::size_t>> allFriendLists() {
        std::vector<std::vector<std::size_t>> lists;
        for (std::size_t id = 0; id < network->numUsers(); ++id) {
            lists.push_back(friendsOf(id));
        }
        return lists;
    }

    bool areFriends(std::size_t a, std::size_t b) {
        const auto friends = friendsOf(a);
        return std::find(friends.begin(), friends.end(), b) != friends.end();
    }

    void expectFriendPath(const std::vector<std::size_t>& path, std::size_t from, std::size_t to,
                          std::size_t hops) {
        ASSERT_EQ(path.size(), hops + 1);
        EXPECT_EQ(path.front(), from);
        EXPECT_EQ(path.back(), to);
        for (std::size_t i = 0; i + 1 < path.size(); ++i) {
            EXPECT_TRUE(areFriends(path[i], path[i + 1]))
                << path[i] << " and " << path[i + 1] << " are not friends";
        }
    }

    std::unique_ptr<Network> network;
};

std::vector<std::size_t> postIds(const std::vector<Post*>& posts) {
    std::vector<std::size_t> ids;
    for (Post* post : posts) {
        ids.push_back(post->getId());
    }
    return ids;
}

std::vector<std::size_t> sorted(std::vector<std::size_t> values) {
    std::sort(values.begin(), values.end());
    return values;
}

// M-001-S2-yrcj keep: shortestPath on the fixture graph follows friendships, matches BFS distance, empty when unreachable
TEST_F(SmallGraph, M_001_S2_yrcj_shortestPathOnFixtureGraph) {
    EXPECT_EQ(network->shortestPath(0, 5), (std::vector<std::size_t>{0, 2, 4, 5}));
    EXPECT_EQ(network->shortestPath(5, 0), (std::vector<std::size_t>{5, 4, 2, 0}));
    expectFriendPath(network->shortestPath(0, 3), 0, 3, 2);
    expectFriendPath(network->shortestPath(1, 4), 1, 4, 3);
    expectFriendPath(network->shortestPath(0, 1), 0, 1, 1);
    EXPECT_EQ(network->shortestPath(6, 7), (std::vector<std::size_t>{6, 7}));

    EXPECT_TRUE(network->shortestPath(0, 6).empty());
    EXPECT_TRUE(network->shortestPath(7, 3).empty());
    EXPECT_TRUE(network->shortestPath(0, 8).empty());
    EXPECT_TRUE(network->shortestPath(8, 0).empty());
}

// M-001-S4-yrcj keep: distanceUser picks the lowest id at exactly d hops, or to = size_t(-1) and an empty path
TEST_F(SmallGraph, M_001_S4_yrcj_distanceUserLowestIdAtDistance) {
    std::size_t to = 99;
    // Users 3 and 4 are both 2 hops from 0; 3 is the lowest id.
    expectFriendPath(network->distanceUser(0, to, 2), 0, 3, 2);
    EXPECT_EQ(to, 3u);

    to = 99;
    EXPECT_EQ(network->distanceUser(0, to, 3), (std::vector<std::size_t>{0, 2, 4, 5}));
    EXPECT_EQ(to, 5u);

    to = 99;
    // Users 1 and 2 are both 1 hop from 0.
    EXPECT_EQ(network->distanceUser(0, to, 1), (std::vector<std::size_t>{0, 1}));
    EXPECT_EQ(to, 1u);

    to = 99;
    EXPECT_TRUE(network->distanceUser(0, to, 4).empty());
    EXPECT_EQ(to, kNoId);

    to = 99;
    EXPECT_TRUE(network->distanceUser(8, to, 1).empty());
    EXPECT_EQ(to, kNoId);

    to = 99;
    EXPECT_TRUE(network->distanceUser(6, to, 2).empty());
    EXPECT_EQ(to, kNoId);
}

// M-001-S5-yrcj keep: suggestFriends returns only the distance-2 users with the most common friends and that count as score
TEST_F(SmallGraph, M_001_S5_yrcj_suggestFriendsHighestCommonCount) {
    std::size_t score = 99;
    // From 0: user 3 shares friends 1 and 2, user 4 shares only 2; user 5 is 3 hops away.
    EXPECT_EQ(network->suggestFriends(0, score), (std::vector<std::size_t>{3}));
    EXPECT_EQ(score, 2u);

    score = 99;
    // From 4: users 0 and 3 each share friend 2.
    EXPECT_EQ(sorted(network->suggestFriends(4, score)), (std::vector<std::size_t>{0, 3}));
    EXPECT_EQ(score, 1u);

    score = 99;
    EXPECT_EQ(network->suggestFriends(5, score), (std::vector<std::size_t>{2}));
    EXPECT_EQ(score, 1u);

    score = 99;
    // 6's only reachable user is its direct friend 7.
    EXPECT_TRUE(network->suggestFriends(6, score).empty());
    EXPECT_EQ(score, 0u);

    score = 99;
    EXPECT_TRUE(network->suggestFriends(8, score).empty());
    EXPECT_EQ(score, 0u);
}

// M-001-S6-yrcj keep: addConnection/removeConnection update both lists, -1 for unknown or equal names, getId -1 for unknown
TEST_F(SmallGraph, M_001_S6_yrcj_connectionsUpdateBothListsAndRejectBadNames) {
    EXPECT_EQ(network->addConnection("Ada Quill", "Fenn Galt"), 0);
    EXPECT_EQ(sorted(friendsOf(0)), (std::vector<std::size_t>{1, 2, 5}));
    EXPECT_EQ(sorted(friendsOf(5)), (std::vector<std::size_t>{0, 4}));

    EXPECT_EQ(network->removeConnection("Bram Ostler", "Ada Quill"), 0);
    EXPECT_EQ(sorted(friendsOf(0)), (std::vector<std::size_t>{2, 5}));
    EXPECT_EQ(friendsOf(1), (std::vector<std::size_t>{3}));

    const auto before = allFriendLists();
    EXPECT_EQ(network->addConnection("Ada Quill", "Nobody Here"), -1);
    EXPECT_EQ(network->addConnection("Nobody Here", "Ada Quill"), -1);
    EXPECT_EQ(network->addConnection("Ada Quill", "Ada Quill"), -1);
    EXPECT_EQ(network->removeConnection("Cora Vint", "Nobody Here"), -1);
    EXPECT_EQ(network->removeConnection("Nobody Here", "Cora Vint"), -1);
    EXPECT_EQ(network->removeConnection("Cora Vint", "Cora Vint"), -1);
    EXPECT_EQ(allFriendLists(), before);

    EXPECT_EQ(network->getId("Nobody Here"), kNoId);
    EXPECT_EQ(network->getId(""), kNoId);
    EXPECT_EQ(network->getId("Cora Vint"), 2u);
}

// M-001-S6-yrcj keep: addFriend of an id already in the friend list leaves the list unchanged
TEST_F(SmallGraph, M_001_S6_yrcj_addFriendIgnoresDuplicate) {
    User* ada = network->getUser(0);
    ASSERT_NE(ada, nullptr);
    ada->addFriend(1);
    ada->addFriend(2);
    EXPECT_EQ(ada->getFriends(), (std::vector<std::size_t>{1, 2}));

    EXPECT_EQ(network->addConnection("Ada Quill", "Bram Ostler"), 0);
    EXPECT_EQ(friendsOf(0), (std::vector<std::size_t>{1, 2}));
    EXPECT_EQ(friendsOf(1), (std::vector<std::size_t>{0, 3}));
}

// M-001-S7-yrcj keep: readUsers holds every user and friendship from the legacy file
TEST_F(SmallGraph, M_001_S7_yrcj_readUsersLoadsLegacyFile) {
    const std::vector<std::string> names = {"Ada Quill", "Bram Ostler", "Cora Vint",
                                            "Dov Marsh", "Elin Rook",   "Fenn Galt",
                                            "Gil Toms",  "Hana Pell",   "Ivo Sarn"};
    const std::vector<std::vector<std::size_t>> friends = {
        {1, 2}, {0, 3}, {0, 3, 4}, {1, 2}, {2, 5}, {4}, {7}, {6}, {}};
    for (std::size_t id = 0; id < names.size(); ++id) {
        SCOPED_TRACE("user " + std::to_string(id));
        User* user = network->getUser(id);
        ASSERT_NE(user, nullptr);
        EXPECT_EQ(user->getId(), id);
        EXPECT_EQ(user->getName(), names[id]);
        EXPECT_EQ(network->getId(names[id]), id);
        EXPECT_EQ(user->getFriends(), friends[id]);
    }
    EXPECT_EQ(network->getUser(0)->getYear(), 1990u);
    EXPECT_EQ(network->getUser(0)->getZip(), 90210u);
    EXPECT_EQ(network->getUser(4)->getYear(), 2001u);
    EXPECT_EQ(network->getUser(4)->getZip(), 30301u);
}

// M-001-S7-yrcj keep: readPosts puts incoming posts on the owner and a plain copy on the author; displayPosts keeps load order for both flags
TEST_F(SmallGraph, M_001_S7_yrcj_readPostsAndDisplayPostsInLoadOrder) {
    ASSERT_EQ(network->readPosts(dataPath("small_posts.txt").c_str()), 0);

    for (bool flag : {true, false}) {
        SCOPED_TRACE(flag ? "showOnlyPublic=true" : "showOnlyPublic=false");
        EXPECT_EQ(postIds(network->displayPosts("Ada Quill", 10, flag)),
                  (std::vector<std::size_t>{0, 1, 2}));
        EXPECT_EQ(postIds(network->displayPosts("Ada Quill", 2, flag)),
                  (std::vector<std::size_t>{0, 1}));
        EXPECT_EQ(postIds(network->displayPosts("Ada Quill", 3, flag)),
                  (std::vector<std::size_t>{0, 1, 2}));
        EXPECT_EQ(postIds(network->displayPosts("Bram Ostler", 10, flag)),
                  (std::vector<std::size_t>{1, 3}));
        EXPECT_EQ(postIds(network->displayPosts("Bram Ostler", 1, flag)),
                  (std::vector<std::size_t>{1}));
        EXPECT_EQ(postIds(network->displayPosts("Cora Vint", 10, flag)),
                  (std::vector<std::size_t>{2}));
        EXPECT_EQ(postIds(network->displayPosts("Dov Marsh", 10, flag)),
                  (std::vector<std::size_t>{4}));
        EXPECT_EQ(postIds(network->displayPosts("Elin Rook", 10, flag)),
                  (std::vector<std::size_t>{4}));
        EXPECT_TRUE(network->displayPosts("Fenn Galt", 10, flag).empty());
        EXPECT_TRUE(network->displayPosts("Ivo Sarn", 10, flag).empty());
        EXPECT_TRUE(network->displayPosts("Ada Quill", 0, flag).empty());
    }

    const auto adaWall = network->displayPosts("Ada Quill", 10, false);
    ASSERT_EQ(adaWall.size(), 3u);
    EXPECT_EQ(dynamic_cast<IncomingPost*>(adaWall[0]), nullptr);
    EXPECT_EQ(adaWall[0]->getMessage(), "Morning run done");
    EXPECT_EQ(adaWall[0]->getLikes(), 3u);

    auto* fromBram = dynamic_cast<IncomingPost*>(adaWall[1]);
    ASSERT_NE(fromBram, nullptr);
    EXPECT_TRUE(fromBram->isPublic());
    EXPECT_NE(fromBram->getMessage().find("Nice photo"), std::string::npos);
    EXPECT_EQ(fromBram->getLikes(), 1u);

    auto* fromCora = dynamic_cast<IncomingPost*>(adaWall[2]);
    ASSERT_NE(fromCora, nullptr);
    EXPECT_FALSE(fromCora->isPublic());
    EXPECT_NE(fromCora->getMessage().find("See you Friday"), std::string::npos);

    const auto bramWall = network->displayPosts("Bram Ostler", 10, false);
    ASSERT_EQ(bramWall.size(), 2u);
    EXPECT_EQ(dynamic_cast<IncomingPost*>(bramWall[0]), nullptr);
    EXPECT_EQ(bramWall[0]->getMessage(), "Nice photo");
    EXPECT_EQ(bramWall[0]->getLikes(), 1u);
    EXPECT_EQ(dynamic_cast<IncomingPost*>(bramWall[1]), nullptr);
    EXPECT_EQ(bramWall[1]->getMessage(), "Garden update");

    const auto coraWall = network->displayPosts("Cora Vint", 10, false);
    ASSERT_EQ(coraWall.size(), 1u);
    EXPECT_EQ(dynamic_cast<IncomingPost*>(coraWall[0]), nullptr);
    EXPECT_EQ(coraWall[0]->getMessage(), "See you Friday");

    const auto dovWall = network->displayPosts("Dov Marsh", 10, false);
    ASSERT_EQ(dovWall.size(), 1u);
    auto* fromElin = dynamic_cast<IncomingPost*>(dovWall[0]);
    ASSERT_NE(fromElin, nullptr);
    EXPECT_TRUE(fromElin->isPublic());

    const auto elinWall = network->displayPosts("Elin Rook", 10, false);
    ASSERT_EQ(elinWall.size(), 1u);
    EXPECT_EQ(dynamic_cast<IncomingPost*>(elinWall[0]), nullptr);
    EXPECT_EQ(elinWall[0]->getMessage(), "Lunch today");
}

// M-001-S8-yrcj error: readUsers on a path that does not exist returns -1 and adds no user
TEST(GraphBehavior, M_001_S8_yrcj_readUsersMissingPathAddsNothing) {
    TempDir dir;
    const std::string missing = (dir.path() / "does_not_exist_users.txt").string();
    auto network = std::make_unique<Network>();
    EXPECT_EQ(network->readUsers(missing.c_str()), -1);
    EXPECT_EQ(network->numUsers(), 0u);
}

// M-001-S8-yrcj error: readPosts on a path that does not exist returns -1 and adds no post
TEST_F(SmallGraph, M_001_S8_yrcj_readPostsMissingPathAddsNothing) {
    TempDir dir;
    const std::string missing = (dir.path() / "does_not_exist_posts.txt").string();
    EXPECT_EQ(network->readPosts(missing.c_str()), -1);
    EXPECT_EQ(network->numUsers(), 9u);
    for (std::size_t id = 0; id < network->numUsers(); ++id) {
        const std::string name = network->getUser(id)->getName();
        SCOPED_TRACE(name);
        EXPECT_TRUE(network->displayPosts(name, 100, false).empty());
    }
}

// M-001-S10-yrcj edge: a users file whose count line is 0 loads as an empty network and groups() is empty
TEST(GraphBehavior, M_001_S10_yrcj_emptyUsersFileGivesEmptyNetwork) {
    TempDir dir;
    const auto path = dir.path() / "empty_users.txt";
    writeUsersFile(path, {}, {});
    auto network = std::make_unique<Network>();
    EXPECT_EQ(network->readUsers(path.string().c_str()), 0);
    EXPECT_EQ(network->numUsers(), 0u);
    EXPECT_TRUE(network->groups().empty());
}

// M-001-S11-yrcj edge: shortestPath(a, a) returns the one-element path {a}
TEST_F(SmallGraph, M_001_S11_yrcj_selfPathIsSingleElement) {
    EXPECT_EQ(network->shortestPath(0, 0), (std::vector<std::size_t>{0}));
    EXPECT_EQ(network->shortestPath(5, 5), (std::vector<std::size_t>{5}));
    EXPECT_EQ(network->shortestPath(8, 8), (std::vector<std::size_t>{8}));
}

}  // namespace
