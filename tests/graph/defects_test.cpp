#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <regex>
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

using graphstore::test::dataPath;
using graphstore::test::TempDir;
using graphstore::test::writeUsersFile;

constexpr std::size_t kNoId = static_cast<std::size_t>(-1);

std::string defectsPath(const std::string& fileName) { return dataPath("defects/" + fileName); }

std::vector<std::string> linesOf(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        lines.push_back(line);
    }
    return lines;
}

std::vector<std::size_t> postIds(const std::vector<Post*>& posts) {
    std::vector<std::size_t> ids;
    for (Post* post : posts) {
        ids.push_back(post->getId());
    }
    return ids;
}

void writeText(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    ASSERT_TRUE(out) << "cannot open " << path;
    out << text;
}

// Plain posts file in the legacy format: count, then per post id, message, owner id, likes.
std::string plainPostsText(std::size_t count, std::size_t owners) {
    std::string text = std::to_string(count) + "\n";
    for (std::size_t id = 0; id < count; ++id) {
        text += std::to_string(id) + "\npost number " + std::to_string(id) + "\n" +
                std::to_string(id % owners) + "\n" + std::to_string(id) + "\n";
    }
    return text;
}

struct ReactionSnapshot {
    std::vector<std::size_t> laughed;
    std::vector<std::size_t> loved;
    std::vector<std::size_t> hated;

    bool operator==(const ReactionSnapshot& other) const {
        return laughed == other.laughed && loved == other.loved && hated == other.hated;
    }
};

ReactionSnapshot snapshotOf(Post* post) {
    return {post->getUsersWhoLaughed(), post->getUsersWhoLoved(), post->getUsersWhoHated()};
}

// Every post on every wall, in wall order then load order.
std::vector<Post*> allPosts(Network& network) {
    std::vector<Post*> posts;
    for (std::size_t id = 0; id < network.numUsers(); ++id) {
        for (Post* post : network.displayPosts(network.getUser(id)->getName(), 1000, false)) {
            posts.push_back(post);
        }
    }
    return posts;
}

void expectReactionsBounded(Post* post, std::size_t users) {
    SCOPED_TRACE("post " + std::to_string(post->getId()));
    const std::vector<std::size_t>* lists[] = {&post->getUsersWhoLaughed(),
                                               &post->getUsersWhoLoved(),
                                               &post->getUsersWhoHated()};
    const char* kinds[] = {"laughed", "loved", "hated"};
    for (std::size_t k = 0; k < 3; ++k) {
        SCOPED_TRACE(kinds[k]);
        const auto& list = *lists[k];
        EXPECT_LE(list.size(), users);
        EXPECT_EQ(std::set<std::size_t>(list.begin(), list.end()).size(), list.size())
            << "reactor ids repeat";
        for (std::size_t reactor : list) {
            EXPECT_LT(reactor, users);
        }
    }
    EXPECT_EQ(post->getLaughs(), post->getUsersWhoLaughed().size());
    EXPECT_EQ(post->getLoves(), post->getUsersWhoLoved().size());
    EXPECT_EQ(post->getHates(), post->getUsersWhoHated().size());
}

class LoadedGraph : public ::testing::Test {
protected:
    void SetUp() override {
        network = std::make_unique<Network>();
        ASSERT_EQ(network->readUsers(dataPath("small_users.txt").c_str(), usersDiag), 0);
        ASSERT_EQ(network->numUsers(), 9u);
    }

    std::ostringstream usersDiag;
    std::unique_ptr<Network> network;
};

// M-003-S2-yrcj normal: addPost on a loaded network gives the new post id one above the largest post id so far and an incoming post shows the author name
TEST_F(LoadedGraph, M_003_S2_yrcj_addPostIdFollowsLargestAndIncomingNamesAuthor) {
    std::ostringstream postsDiag;
    // small_posts.txt holds post ids 0..4.
    ASSERT_EQ(network->readPosts(dataPath("small_posts.txt").c_str(), postsDiag), 0);

    network->addPost(5, "Fresh plain post", 2, false, 5, true);
    const auto fennWall = network->displayPosts("Fenn Galt", 10, false);
    ASSERT_EQ(fennWall.size(), 1u);
    EXPECT_EQ(fennWall[0]->getId(), 5u);
    EXPECT_EQ(fennWall[0]->getMessage(), "Fresh plain post");

    // Incoming post on Ivo Sarn's wall written by Hana Pell (id 7).
    network->addPost(8, "Welcome aboard", 0, true, 7, true);
    const auto ivoWall = network->displayPosts("Ivo Sarn", 10, false);
    ASSERT_EQ(ivoWall.size(), 1u);
    EXPECT_EQ(ivoWall[0]->getId(), 6u);
    auto* incoming = dynamic_cast<IncomingPost*>(ivoWall[0]);
    ASSERT_NE(incoming, nullptr);
    EXPECT_NE(incoming->displayPost().find("Hana Pell"), std::string::npos)
        << incoming->displayPost();
    EXPECT_NE(incoming->getMessage().find("Welcome aboard"), std::string::npos);

    network->addPost(6, "Third new post", 0, false, 6, false);
    const auto gilWall = network->displayPosts("Gil Toms", 10, false);
    ASSERT_EQ(gilWall.size(), 1u);
    EXPECT_EQ(gilWall[0]->getId(), 7u);
}

// M-003-S3-yrcj edge: deleteFriend of an absent id leaves an empty list empty and a non-empty list unchanged
TEST_F(LoadedGraph, M_003_S3_yrcj_deleteFriendOfAbsentIdIsNoOp) {
    User* ivo = network->getUser(8);
    ASSERT_NE(ivo, nullptr);
    ASSERT_TRUE(ivo->getFriends().empty());
    ivo->deleteFriend(3);
    EXPECT_TRUE(ivo->getFriends().empty());
    ivo->deleteFriend(0);
    EXPECT_TRUE(ivo->getFriends().empty());

    User* cora = network->getUser(2);
    ASSERT_NE(cora, nullptr);
    ASSERT_EQ(cora->getFriends(), (std::vector<std::size_t>{0, 3, 4}));
    cora->deleteFriend(5);
    EXPECT_EQ(cora->getFriends(), (std::vector<std::size_t>{0, 3, 4}));
    cora->deleteFriend(kNoId);
    EXPECT_EQ(cora->getFriends(), (std::vector<std::size_t>{0, 3, 4}));
    cora->deleteFriend(3);
    EXPECT_EQ(cora->getFriends(), (std::vector<std::size_t>{0, 4}));
}

// M-003-S4-yrcj edge: displayPosts for a name no user has returns an empty vector
TEST_F(LoadedGraph, M_003_S4_yrcj_displayPostsUnknownNameIsEmpty) {
    std::ostringstream postsDiag;
    ASSERT_EQ(network->readPosts(dataPath("small_posts.txt").c_str(), postsDiag), 0);
    EXPECT_TRUE(network->displayPosts("Nobody Here", 10, false).empty());
    EXPECT_TRUE(network->displayPosts("Nobody Here", 10, true).empty());
    EXPECT_TRUE(network->displayPosts("", 10, false).empty());
    EXPECT_TRUE(network->displayPosts("ada quill", 10, false).empty());
}

// M-003-S5-yrcj edge: shortestPath and distanceUser and suggestFriends called with id equal to numUsers or size_t(-1) return empty results with no out-of-bounds read under ASan
TEST_F(LoadedGraph, M_003_S5_yrcj_outOfRangeIdsGiveEmptyResults) {
    const std::size_t past = network->numUsers();
    for (std::size_t bad : {past, kNoId}) {
        SCOPED_TRACE("id " + std::to_string(bad));
        EXPECT_TRUE(network->shortestPath(bad, 0).empty());
        EXPECT_TRUE(network->shortestPath(0, bad).empty());
        EXPECT_TRUE(network->shortestPath(bad, bad).empty());

        std::size_t to = 99;
        EXPECT_TRUE(network->distanceUser(bad, to, 1).empty());
        EXPECT_EQ(to, kNoId);
        to = 99;
        EXPECT_TRUE(network->distanceUser(bad, to, 0).empty());
        EXPECT_EQ(to, kNoId);

        std::size_t score = 99;
        EXPECT_TRUE(network->suggestFriends(bad, score).empty());
    }
}

// M-003-S5-yrcj edge: on a network with 0 users every id is out of range
TEST(Defects, M_003_S5_yrcj_emptyNetworkQueriesGiveEmptyResults) {
    Network network;
    EXPECT_TRUE(network.shortestPath(0, 0).empty());
    std::size_t to = 99;
    EXPECT_TRUE(network.distanceUser(0, to, 1).empty());
    EXPECT_EQ(to, kNoId);
    std::size_t score = 99;
    EXPECT_TRUE(network.suggestFriends(0, score).empty());
}

// M-003-S6-yrcj edge: on a 3-user network with a fixed seed every post gets at most 3 distinct reactor ids per kind all below numUsers and getLaughs/getLoves/getHates equal the list sizes and a second load with the same seed gives identical reactions
TEST(Defects, M_003_S6_yrcj_seededReactionsBoundedAndReproducible) {
    TempDir dir;
    const auto usersPath = dir.path() / "three_users.txt";
    const auto postsPath = dir.path() / "three_posts.txt";
    writeUsersFile(usersPath, {"Ana Bell", "Ben Coe", "Cy Dunn"}, {{0, 1}, {1, 2}});
    writeText(postsPath, plainPostsText(12, 3));

    auto load = [&](std::uint32_t seed) {
        auto network = std::make_unique<Network>();
        network->setRandomSeed(seed);
        std::ostringstream diag;
        EXPECT_EQ(network->readUsers(usersPath.string().c_str(), diag), 0);
        EXPECT_EQ(network->readPosts(postsPath.string().c_str(), diag), 0);
        EXPECT_EQ(diag.str(), "");
        return network;
    };

    auto first = load(20261225u);
    ASSERT_EQ(first->numUsers(), 3u);
    const auto firstPosts = allPosts(*first);
    ASSERT_EQ(firstPosts.size(), 12u);
    for (Post* post : firstPosts) {
        expectReactionsBounded(post, 3);
    }

    auto second = load(20261225u);
    const auto secondPosts = allPosts(*second);
    ASSERT_EQ(secondPosts.size(), firstPosts.size());
    for (std::size_t i = 0; i < firstPosts.size(); ++i) {
        SCOPED_TRACE("post index " + std::to_string(i));
        EXPECT_EQ(secondPosts[i]->getId(), firstPosts[i]->getId());
        EXPECT_TRUE(snapshotOf(secondPosts[i]) == snapshotOf(firstPosts[i]))
            << "same seed and files gave different reactions";
    }
}

// M-003-S7-yrcj error: readUsers on tests/data/defects/bad_id_users.txt whose third record has id 7 returns -1 and keeps the two records before it and writes one diag line naming the file and line and id 7
TEST(Defects, M_003_S7_yrcj_readUsersStopsAtMismatchedId) {
    const std::string path = defectsPath("bad_id_users.txt");
    Network network;
    std::ostringstream diag;
    EXPECT_EQ(network.readUsers(path.c_str(), diag), -1);

    ASSERT_EQ(network.numUsers(), 2u);
    EXPECT_EQ(network.getUser(0)->getName(), "Ada Quill");
    EXPECT_EQ(network.getUser(0)->getYear(), 1990u);
    EXPECT_EQ(network.getUser(0)->getZip(), 90210u);
    EXPECT_EQ(network.getUser(0)->getFriends(), (std::vector<std::size_t>{1}));
    EXPECT_EQ(network.getUser(1)->getName(), "Bram Ostler");
    EXPECT_EQ(network.getUser(1)->getFriends(), (std::vector<std::size_t>{0}));
    EXPECT_EQ(network.getId("Cora Vint"), kNoId);
    EXPECT_EQ(network.getId("Dov Marsh"), kNoId);

    // The "7:" record header is line 12 of the file.
    EXPECT_EQ(diag.str(), path + ":12: user id 7 does not match position 2\n");
}

// M-003-S8-yrcj error: readUsers drops a friend id that names no user and returns -1 with one diag line for it while every other record loads
TEST(Defects, M_003_S8_yrcj_readUsersDropsDanglingFriendId) {
    const std::string path = defectsPath("dangling_friend_users.txt");
    Network network;
    std::ostringstream diag;
    EXPECT_EQ(network.readUsers(path.c_str(), diag), -1);

    ASSERT_EQ(network.numUsers(), 3u);
    EXPECT_EQ(network.getUser(0)->getName(), "Ada Quill");
    EXPECT_EQ(network.getUser(0)->getFriends(), (std::vector<std::size_t>{1}));
    EXPECT_EQ(network.getUser(1)->getName(), "Bram Ostler");
    EXPECT_EQ(network.getUser(1)->getFriends(), (std::vector<std::size_t>{0}));
    EXPECT_EQ(network.getUser(2)->getName(), "Cora Vint");
    EXPECT_EQ(network.getUser(2)->getYear(), 1992u);
    EXPECT_EQ(network.getUser(2)->getZip(), 60614u);
    EXPECT_TRUE(network.getUser(2)->getFriends().empty());

    const auto lines = linesOf(diag.str());
    ASSERT_EQ(lines.size(), 1u) << diag.str();
    // Ada's friend line "1 3" is line 6; id 3 equals the user count.
    const std::string prefix = path + ":6:";
    ASSERT_EQ(lines[0].rfind(prefix, 0), 0u) << lines[0];
    EXPECT_TRUE(std::regex_search(lines[0].substr(prefix.size()), std::regex("\\b3\\b")))
        << lines[0];
}

// M-003-S8-yrcj error: readPosts on tests/data/defects/unknown_refs_posts.txt skips only the posts with an unknown owner id or author name and returns -1 with one diag line per dropped post while every other record loads
TEST_F(LoadedGraph, M_003_S8_yrcj_readPostsSkipsUnknownOwnerAndAuthor) {
    const std::string path = defectsPath("unknown_refs_posts.txt");
    std::ostringstream diag;
    EXPECT_EQ(network->readPosts(path.c_str(), diag), -1);

    // Post 0: Ada's own post. Post 3: incoming on Cora's wall from Ada, plain copy on Ada's.
    EXPECT_EQ(postIds(network->displayPosts("Ada Quill", 10, false)),
              (std::vector<std::size_t>{0, 3}));
    const auto coraWall = network->displayPosts("Cora Vint", 10, false);
    ASSERT_EQ(coraWall.size(), 1u);
    EXPECT_EQ(coraWall[0]->getId(), 3u);
    auto* fromAda = dynamic_cast<IncomingPost*>(coraWall[0]);
    ASSERT_NE(fromAda, nullptr);
    EXPECT_FALSE(fromAda->isPublic());
    EXPECT_NE(fromAda->getMessage().find("Last valid"), std::string::npos);
    for (const char* name : {"Bram Ostler", "Dov Marsh", "Elin Rook", "Fenn Galt", "Gil Toms",
                             "Hana Pell", "Ivo Sarn"}) {
        SCOPED_TRACE(name);
        EXPECT_TRUE(network->displayPosts(name, 10, false).empty());
    }

    const auto lines = linesOf(diag.str());
    ASSERT_EQ(lines.size(), 2u) << diag.str();
    const std::regex located("^" + std::regex_replace(path, std::regex(R"([.^$|()\[\]{}*+?\\])"),
                                                      R"(\$&)") +
                             ":[0-9]+: .+");
    for (const auto& line : lines) {
        EXPECT_TRUE(std::regex_match(line, located)) << line;
    }
}

// M-003-S11-yrcj edge: readUsers on an empty users file returns -1 and loads 0 users
TEST(Defects, M_003_S11_yrcj_readUsersEmptyFileFails) {
    TempDir dir;
    const auto path = dir.path() / "empty_users.txt";
    writeText(path, "");
    Network network;
    std::ostringstream diag;
    EXPECT_EQ(network.readUsers(path.string().c_str(), diag), -1);
    EXPECT_EQ(network.numUsers(), 0u);
}

// M-003-S11-yrcj edge: readUsers on a file holding only the count line 0 returns 0 with 0 users
TEST(Defects, M_003_S11_yrcj_readUsersCountZeroSucceeds) {
    TempDir dir;
    const auto path = dir.path() / "count_zero_users.txt";
    writeText(path, "0\n");
    Network network;
    std::ostringstream diag;
    EXPECT_EQ(network.readUsers(path.string().c_str(), diag), 0);
    EXPECT_EQ(network.numUsers(), 0u);
    EXPECT_EQ(diag.str(), "");
}

// M-003-S11-yrcj edge: readPosts on an empty posts file returns -1 and adds no post
TEST_F(LoadedGraph, M_003_S11_yrcj_readPostsEmptyFileFails) {
    TempDir dir;
    const auto path = dir.path() / "empty_posts.txt";
    writeText(path, "");
    std::ostringstream diag;
    EXPECT_EQ(network->readPosts(path.string().c_str(), diag), -1);
    EXPECT_TRUE(allPosts(*network).empty());
}

// M-003-S12-yrcj edge: on a 0-user network readPosts of tests/data/defects/unknown_refs_posts.txt drops every post with one diag line each and returns -1
TEST(Defects, M_003_S12_yrcj_readPostsOnEmptyNetworkDropsAll) {
    Network network;
    std::ostringstream diag;
    EXPECT_EQ(network.readPosts(defectsPath("unknown_refs_posts.txt").c_str(), diag), -1);
    EXPECT_EQ(network.numUsers(), 0u);
    EXPECT_EQ(linesOf(diag.str()).size(), 4u) << diag.str();
}

// M-003-S12-yrcj edge: addPost on a 0-user network adds no post
TEST(Defects, M_003_S12_yrcj_addPostOnEmptyNetworkAddsNothing) {
    Network network;
    network.addPost(0, "Into the void", 1, false, 0, true);
    network.addPost(0, "Incoming into the void", 0, true, 0, false);
    EXPECT_EQ(network.numUsers(), 0u);

    // A user added afterwards takes id 0 and must start with an empty wall.
    network.addUser(std::make_unique<User>(0, "Solo Rider", 1990, 10000, std::vector<std::size_t>{}));
    ASSERT_EQ(network.numUsers(), 1u);
    EXPECT_TRUE(network.displayPosts("Solo Rider", 10, false).empty());
}

// M-003-S12-yrcj edge: on a 1-user network every loaded post has at most 1 reactor id per kind and that id is 0
TEST(Defects, M_003_S12_yrcj_oneUserReactionsOnlyFromUserZero) {
    TempDir dir;
    const auto usersPath = dir.path() / "one_user.txt";
    const auto postsPath = dir.path() / "one_user_posts.txt";
    writeUsersFile(usersPath, {"Solo Rider"}, {});
    writeText(postsPath, plainPostsText(10, 1));

    for (std::uint32_t seed : {1u, 7u, 99u, 20261225u}) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        Network network;
        network.setRandomSeed(seed);
        std::ostringstream diag;
        ASSERT_EQ(network.readUsers(usersPath.string().c_str(), diag), 0);
        ASSERT_EQ(network.readPosts(postsPath.string().c_str(), diag), 0);
        const auto posts = allPosts(network);
        ASSERT_EQ(posts.size(), 10u);
        for (Post* post : posts) {
            expectReactionsBounded(post, 1);
            for (const auto* list : {&post->getUsersWhoLaughed(), &post->getUsersWhoLoved(),
                                     &post->getUsersWhoHated()}) {
                if (!list->empty()) {
                    EXPECT_EQ(list->front(), 0u);
                }
            }
        }
    }
}

}  // namespace
