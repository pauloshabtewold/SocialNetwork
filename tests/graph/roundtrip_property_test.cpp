#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "network.h"
#include "support/graph_fixture.h"
#include "user.h"

namespace {

using graphstore::test::adjacencyOf;
using graphstore::test::Edge;
using graphstore::test::randomGraph;
using graphstore::test::TempDir;

constexpr std::uint32_t kSeeds[] = {1u,   4u,   9u,    16u,   25u,   36u,   49u,
                                    64u,  81u,  100u,  121u,  144u,  169u,  196u,
                                    225u, 256u, 1024u, 4096u, 65536u, 20261225u};
constexpr double kEdgeProbabilities[] = {0.0, 0.05, 0.1, 0.25, 0.5};
const char* const kFirstNames[] = {"Ada", "Bram", "Cora", "Dov", "Elin", "Fenn", "Gil", "Hana"};
const char* const kLastNames[] = {"Quill", "Ostler", "Vint", "Marsh", "Rook", "Galt", "Toms"};

struct ExpectedUser {
    std::string name;
    std::size_t year;
    std::size_t zip;
    std::vector<std::size_t> friends;
};

// Users in 1..40 with names holding one or two inner spaces, random years and zips,
// and friend lists from a seeded random undirected graph.
std::vector<ExpectedUser> makeUsers(std::uint32_t seed) {
    std::mt19937 rng(seed ^ 0x5bd1e995u);
    const std::size_t users = 1 + static_cast<std::size_t>(rng() % 40);
    const double p = kEdgeProbabilities[rng() % std::size(kEdgeProbabilities)];
    const std::vector<Edge> edges = randomGraph(seed, users, p);
    const auto adjacency = adjacencyOf(users, edges);

    std::vector<ExpectedUser> result;
    for (std::size_t id = 0; id < users; ++id) {
        std::string name = std::string(kFirstNames[rng() % std::size(kFirstNames)]) + " " +
                           kLastNames[rng() % std::size(kLastNames)];
        if (rng() % 2 == 0) {
            name += " Jr " + std::to_string(id);
        } else {
            name += std::to_string(id);
        }
        const std::size_t year = 1940 + rng() % 70;
        const std::size_t zip = 10000 + rng() % 90000;
        result.push_back({name, year, zip, adjacency[id]});
    }
    return result;
}

// M-003-S1-yrcj normal: writeUsers then readUsers into a fresh Network gives identical names (with spaces) and years and zips and friend lists on seeded random networks
TEST(RoundtripProperty, M_003_S1_yrcj_writeUsersReadUsersPreservesEveryField) {
    for (std::uint32_t seed : kSeeds) {
        const auto expected = makeUsers(seed);
        SCOPED_TRACE("seed=" + std::to_string(seed) + " users=" + std::to_string(expected.size()));

        Network source;
        for (std::size_t id = 0; id < expected.size(); ++id) {
            const auto& u = expected[id];
            source.addUser(std::make_unique<User>(id, u.name, u.year, u.zip, u.friends));
        }
        ASSERT_EQ(source.numUsers(), expected.size());

        TempDir dir;
        const std::string path = (dir.path() / "roundtrip_users.txt").string();
        source.writeUsers(path.c_str());

        Network loaded;
        std::ostringstream diag;
        ASSERT_EQ(loaded.readUsers(path.c_str(), diag), 0) << diag.str();
        EXPECT_EQ(diag.str(), "");
        ASSERT_EQ(loaded.numUsers(), expected.size());

        for (std::size_t id = 0; id < expected.size(); ++id) {
            SCOPED_TRACE("id " + std::to_string(id));
            User* user = loaded.getUser(id);
            ASSERT_NE(user, nullptr);
            EXPECT_EQ(user->getId(), id);
            EXPECT_EQ(user->getName(), expected[id].name);
            EXPECT_EQ(user->getYear(), expected[id].year);
            EXPECT_EQ(user->getZip(), expected[id].zip);
            EXPECT_EQ(user->getFriends(), expected[id].friends);
            EXPECT_EQ(loaded.getId(expected[id].name), id);
        }
    }
}

// M-003-S1-yrcj normal: a name that round-trips through writeUsers and readUsers keeps no leading TAB or space
TEST(RoundtripProperty, M_003_S1_yrcj_roundTrippedNamesHaveNoLeadingWhitespace) {
    const std::vector<std::string> names = {"Ada Quill", "Bram  Ostler", "Cora Vint Jr", "Dov"};
    Network source;
    for (std::size_t id = 0; id < names.size(); ++id) {
        source.addUser(std::make_unique<User>(id, names[id], 1990, 10000 + id,
                                              std::vector<std::size_t>{}));
    }

    TempDir dir;
    const std::string first = (dir.path() / "first.txt").string();
    const std::string second = (dir.path() / "second.txt").string();
    source.writeUsers(first.c_str());

    Network once;
    std::ostringstream diag;
    ASSERT_EQ(once.readUsers(first.c_str(), diag), 0) << diag.str();
    once.writeUsers(second.c_str());

    Network twice;
    ASSERT_EQ(twice.readUsers(second.c_str(), diag), 0) << diag.str();

    for (Network* network : {&once, &twice}) {
        ASSERT_EQ(network->numUsers(), names.size());
        for (std::size_t id = 0; id < names.size(); ++id) {
            SCOPED_TRACE("id " + std::to_string(id));
            const std::string name = network->getUser(id)->getName();
            ASSERT_FALSE(name.empty());
            EXPECT_NE(name.front(), '\t');
            EXPECT_NE(name.front(), ' ');
            EXPECT_EQ(name, names[id]);
        }
    }
}

}  // namespace
