#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "db/network_store.h"
#include "network.h"
#include "support/graph_fixture.h"
#include "user.h"

namespace {

using graphstore::loadUsersFromStore;
using graphstore::saveUsersToStore;
using graphstore::test::adjacencyOf;
using graphstore::test::dataPath;
using graphstore::test::Edge;
using graphstore::test::loadNetwork;
using graphstore::test::randomGraph;
using graphstore::test::TempDir;

struct ExpectedUser {
    std::size_t id;
    std::string name;
    std::size_t year;
    std::size_t zip;
    std::vector<std::size_t> friends;
};

// tests/data/small_users.txt, record by record.
const std::vector<ExpectedUser> kSmallUsers = {
    {0, "Ada Quill", 1990, 90210, {1, 2}},
    {1, "Bram Ostler", 1985, 10001, {0, 3}},
    {2, "Cora Vint", 1992, 60614, {0, 3, 4}},
    {3, "Dov Marsh", 1979, 73301, {1, 2}},
    {4, "Elin Rook", 2001, 30301, {2, 5}},
    {5, "Fenn Galt", 1995, 98101, {4}},
    {6, "Gil Toms", 1988, 21340, {7}},
    {7, "Hana Pell", 1999, 85001, {6}},
    {8, "Ivo Sarn", 2003, 55401, {}},
};

void expectUsers(Network& network, const std::vector<ExpectedUser>& expected) {
    ASSERT_EQ(network.numUsers(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        User* user = network.getUser(i);
        ASSERT_NE(user, nullptr) << "user " << i;
        EXPECT_EQ(user->getId(), expected[i].id) << "user " << i;
        EXPECT_EQ(user->getName(), expected[i].name) << "user " << i;
        EXPECT_EQ(user->getYear(), expected[i].year) << "user " << i;
        EXPECT_EQ(user->getZip(), expected[i].zip) << "user " << i;
        EXPECT_EQ(user->getFriends(), expected[i].friends) << "user " << i;
    }
}

void expectSameUsers(Network& actual, Network& reference, const std::string& context) {
    ASSERT_EQ(actual.numUsers(), reference.numUsers()) << context;
    for (std::size_t i = 0; i < reference.numUsers(); ++i) {
        User* got = actual.getUser(i);
        User* want = reference.getUser(i);
        ASSERT_NE(got, nullptr) << context << " user " << i;
        ASSERT_NE(want, nullptr) << context << " user " << i;
        EXPECT_EQ(got->getId(), want->getId()) << context << " user " << i;
        EXPECT_EQ(got->getName(), want->getName()) << context << " user " << i;
        EXPECT_EQ(got->getYear(), want->getYear()) << context << " user " << i;
        EXPECT_EQ(got->getZip(), want->getZip()) << context << " user " << i;
        EXPECT_EQ(got->getFriends(), want->getFriends()) << context << " user " << i;
    }
}

std::size_t lineCount(const std::string& text) {
    std::size_t lines = 0;
    for (char c : text) {
        if (c == '\n') {
            ++lines;
        }
    }
    return lines;
}

bool startsWith(const std::string& text, const std::string& prefix) {
    return text.rfind(prefix, 0) == 0;
}

// Saves tests/data/small_users.txt as a store at path.
void saveSmallUsersStore(const std::string& path) {
    auto source = loadNetwork(dataPath("small_users.txt"));
    ASSERT_EQ(source->numUsers(), 9u);
    std::ostringstream diag;
    ASSERT_EQ(saveUsersToStore(*source, path.c_str(), diag), 0) << diag.str();
    ASSERT_EQ(diag.str(), "");
}

// Network of users ids 0..users-1 with seeded names, years and zips and the
// friend lists of randomGraph(seed, users, p).
std::unique_ptr<Network> randomNetwork(std::uint32_t seed, std::size_t users, double p) {
    std::mt19937 rng(seed ^ 0x9e3779b9u);
    const std::vector<Edge> edges = randomGraph(seed, users, p);
    const auto adjacency = adjacencyOf(users, edges);
    auto network = std::make_unique<Network>();
    for (std::size_t id = 0; id < users; ++id) {
        std::string name = "Member " + std::to_string(id) + " " + std::string(1 + rng() % 12, 'q');
        const std::size_t year = 1930 + rng() % 90;
        const std::size_t zip = 1000 + rng() % 99000;
        EXPECT_EQ(network->addUser(std::make_unique<User>(id, name, year, zip, adjacency[id])), 0);
    }
    return network;
}

// M-003-S1-xfkd normal: network_store_test.cpp saves the Network loaded from tests/data/small_users.txt with saveUsersToStore and loadUsersFromStore into a fresh Network returns 0 with empty diag and every id and name and year and zip and friend list equal
TEST(NetworkStore, M_003_S1_xfkd_smallUsersRoundTripThroughStore) {
    TempDir dir;
    const std::string path = (dir.path() / "small.gsdb").string();
    saveSmallUsersStore(path);

    Network loaded;
    std::ostringstream diag;
    EXPECT_EQ(loadUsersFromStore(loaded, path.c_str(), diag), 0);
    EXPECT_EQ(diag.str(), "");
    expectUsers(loaded, kSmallUsers);
}

// M-003-S2-xfkd normal: network_store_test.cpp for 50 seeded random graphs of up to 300 users the store round trip with cacheBytes 4096 and with the default cache gives the same users as a writeUsers then readUsers round trip field by field
TEST(NetworkStore, M_003_S2_xfkd_randomGraphsMatchTextRoundTrip) {
    constexpr double kEdgeProbabilities[] = {0.0, 0.01, 0.03, 0.08};
    for (std::uint32_t seed = 1; seed <= 50; ++seed) {
        std::mt19937 sizeRng(seed);
        const std::size_t users = seed == 50 ? 300 : 1 + sizeRng() % 300;
        const double p = kEdgeProbabilities[seed % std::size(kEdgeProbabilities)];
        auto source = randomNetwork(seed, users, p);
        const std::string context = "seed " + std::to_string(seed);

        TempDir dir;
        const std::string textPath = (dir.path() / "users.txt").string();
        ASSERT_EQ(source->writeUsers(textPath.c_str()), 0) << context;
        auto reference = loadNetwork(textPath);
        ASSERT_EQ(reference->numUsers(), users) << context;

        const std::string smallCache = (dir.path() / "cache4096.gsdb").string();
        std::ostringstream diag;
        ASSERT_EQ(saveUsersToStore(*source, smallCache.c_str(), diag, 4096), 0)
            << context << ": " << diag.str();
        Network fromSmall;
        ASSERT_EQ(loadUsersFromStore(fromSmall, smallCache.c_str(), diag, 4096), 0)
            << context << ": " << diag.str();
        EXPECT_EQ(diag.str(), "") << context;
        expectSameUsers(fromSmall, *reference, context + " cacheBytes 4096");

        const std::string defaultCache = (dir.path() / "default.gsdb").string();
        ASSERT_EQ(saveUsersToStore(*source, defaultCache.c_str(), diag), 0)
            << context << ": " << diag.str();
        Network fromDefault;
        ASSERT_EQ(loadUsersFromStore(fromDefault, defaultCache.c_str(), diag), 0)
            << context << ": " << diag.str();
        EXPECT_EQ(diag.str(), "") << context;
        expectSameUsers(fromDefault, *reference, context + " default cache");
    }
}

// M-003-S4-xfkd edge: network_store_test.cpp an empty Network saves a store that loads back with return 0 and numUsers 0
TEST(NetworkStore, M_003_S4_xfkd_emptyNetworkRoundTrips) {
    TempDir dir;
    const std::string path = (dir.path() / "empty.gsdb").string();
    Network empty;
    std::ostringstream diag;
    ASSERT_EQ(saveUsersToStore(empty, path.c_str(), diag), 0) << diag.str();

    Network loaded;
    EXPECT_EQ(loadUsersFromStore(loaded, path.c_str(), diag), 0);
    EXPECT_EQ(diag.str(), "");
    EXPECT_EQ(loaded.numUsers(), 0u);
}

// M-003-S5-xfkd edge: network_store_test.cpp loadUsersFromStore into a Network already holding 2 users returns -1 with one diag line saying user id 0 does not match position 2 and keeps the 2 users
TEST(NetworkStore, M_003_S5_xfkd_loadIntoNonEmptyNetworkStopsAtIdMismatch) {
    TempDir dir;
    const std::string path = (dir.path() / "small.gsdb").string();
    saveSmallUsersStore(path);

    Network target;
    ASSERT_EQ(target.addUser(std::make_unique<User>(0, "Zed Prior", 1970, 11111,
                                                    std::vector<std::size_t>{1})),
              0);
    ASSERT_EQ(target.addUser(std::make_unique<User>(1, "Yara Prior", 1971, 22222,
                                                    std::vector<std::size_t>{0})),
              0);

    std::ostringstream diag;
    EXPECT_EQ(loadUsersFromStore(target, path.c_str(), diag), -1);
    EXPECT_EQ(diag.str(), path + ": user id 0 does not match position 2\n");
    expectUsers(target, {{0, "Zed Prior", 1970, 11111, {1}}, {1, "Yara Prior", 1971, 22222, {0}}});
}

// M-003-S7-xfkd error: network_store_test.cpp one flipped byte inside a user page makes loadUsersFromStore return -1 with one diag line naming the file and the page id and adds no user
TEST(NetworkStore, M_003_S7_xfkd_flippedByteInUserPageIsReported) {
    TempDir dir;
    const std::string path = (dir.path() / "flip.gsdb").string();
    saveSmallUsersStore(path);

    {
        // Page 0 is the meta page; page 1 is the first UserRecords page.
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        ASSERT_TRUE(file);
        const std::streamoff offset = 4096 + 2000;
        file.seekg(offset);
        char byte = 0;
        file.read(&byte, 1);
        ASSERT_TRUE(file);
        byte = static_cast<char>(byte ^ 0x01);
        file.seekp(offset);
        file.write(&byte, 1);
        ASSERT_TRUE(file);
    }

    Network loaded;
    std::ostringstream diag;
    EXPECT_EQ(loadUsersFromStore(loaded, path.c_str(), diag), -1);
    EXPECT_EQ(diag.str(), path + ": page 1: checksum mismatch\n");
    EXPECT_EQ(loaded.numUsers(), 0u);
}

// M-003-S8-xfkd error: network_store_test.cpp a missing path returns -1 with one diag line starting <file>: cannot open file and tests/data/small_users.txt returns -1 with diag <file>: not a GraphStore file and neither adds a user
TEST(NetworkStore, M_003_S8_xfkd_missingPathAndTextFileAreRefused) {
    TempDir dir;
    const std::string missing = (dir.path() / "missing.gsdb").string();
    Network fromMissing;
    std::ostringstream missingDiag;
    EXPECT_EQ(loadUsersFromStore(fromMissing, missing.c_str(), missingDiag), -1);
    EXPECT_TRUE(startsWith(missingDiag.str(), missing + ": cannot open file")) << missingDiag.str();
    EXPECT_EQ(lineCount(missingDiag.str()), 1u) << missingDiag.str();
    EXPECT_EQ(fromMissing.numUsers(), 0u);

    const std::string text = dataPath("small_users.txt");
    Network fromText;
    std::ostringstream textDiag;
    EXPECT_EQ(loadUsersFromStore(fromText, text.c_str(), textDiag), -1);
    EXPECT_EQ(textDiag.str(), text + ": not a GraphStore file\n");
    EXPECT_EQ(fromText.numUsers(), 0u);
}

// M-003-S9-xfkd error: user_store_test.cpp and network_store_test.cpp a zero-byte store file makes loadUsers return NotAGraphStoreFile and loadUsersFromStore return -1 with diag <file>: not a GraphStore file
TEST(NetworkStore, M_003_S9_xfkd_zeroByteStoreIsNotAGraphStoreFile) {
    TempDir dir;
    const std::string path = (dir.path() / "zero.gsdb").string();
    {
        std::ofstream out(path, std::ios::binary);
        ASSERT_TRUE(out);
    }

    Network loaded;
    std::ostringstream diag;
    EXPECT_EQ(loadUsersFromStore(loaded, path.c_str(), diag), -1);
    EXPECT_EQ(diag.str(), path + ": not a GraphStore file\n");
    EXPECT_EQ(loaded.numUsers(), 0u);
}

}  // namespace
