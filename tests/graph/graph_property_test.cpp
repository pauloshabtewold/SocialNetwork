#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "network.h"
#include "support/graph_fixture.h"
#include "user.h"

namespace {

using graphstore::test::adjacencyOf;
using graphstore::test::Edge;
using graphstore::test::loadNetwork;
using graphstore::test::randomGraph;
using graphstore::test::referenceBfsDistance;
using graphstore::test::TempDir;
using graphstore::test::writeUsersFile;

constexpr std::uint32_t kSeeds[] = {1u,    2u,    3u,    5u,    8u,     13u,    21u,
                                    34u,   55u,   89u,   144u,  233u,   377u,   610u,
                                    987u,  1597u, 2584u, 4181u, 6765u,  10946u};
constexpr double kEdgeProbabilities[] = {0.0, 0.02, 0.05, 0.1, 0.3};

struct RandomCase {
    std::size_t users;
    double edgeProbability;
    std::vector<Edge> edges;
};

// Users in 1..60 and an edge probability, both derived from the seed.
RandomCase makeCase(std::uint32_t seed) {
    std::mt19937 rng(seed ^ 0x9e3779b9u);
    const std::size_t users = 1 + static_cast<std::size_t>(rng() % 60);
    const double p = kEdgeProbabilities[rng() % std::size(kEdgeProbabilities)];
    return {users, p, randomGraph(seed, users, p)};
}

std::unique_ptr<Network> writeAndLoad(const TempDir& dir, const RandomCase& c) {
    std::vector<std::string> names;
    for (std::size_t id = 0; id < c.users; ++id) {
        names.push_back("user" + std::to_string(id));
    }
    const auto path = dir.path() / "random_users.txt";
    writeUsersFile(path, names, c.edges);
    return loadNetwork(path.string());
}

std::string traceOf(std::uint32_t seed, const RandomCase& c) {
    return "seed=" + std::to_string(seed) + " users=" + std::to_string(c.users) +
           " p=" + std::to_string(c.edgeProbability) + " edges=" + std::to_string(c.edges.size());
}

// M-001-S2-yrcj keep: on seeded random graphs shortestPath follows friendships and has reference BFS length, empty when unreachable
TEST(GraphProperty, M_001_S2_yrcj_shortestPathMatchesReferenceBfs) {
    for (std::uint32_t seed : kSeeds) {
        const RandomCase c = makeCase(seed);
        SCOPED_TRACE(traceOf(seed, c));
        TempDir dir;
        auto network = writeAndLoad(dir, c);
        ASSERT_EQ(network->numUsers(), c.users);
        const auto adjacency = adjacencyOf(c.users, c.edges);

        for (std::size_t from = 0; from < c.users; ++from) {
            for (std::size_t to = 0; to < c.users; ++to) {
                const auto expected = referenceBfsDistance(adjacency, from, to);
                const auto path = network->shortestPath(from, to);
                if (!expected) {
                    ASSERT_TRUE(path.empty()) << "from=" << from << " to=" << to;
                    continue;
                }
                ASSERT_EQ(path.size(), *expected + 1) << "from=" << from << " to=" << to;
                ASSERT_EQ(path.front(), from);
                ASSERT_EQ(path.back(), to);
                for (std::size_t i = 0; i + 1 < path.size(); ++i) {
                    const auto& next = adjacency[path[i]];
                    ASSERT_NE(std::find(next.begin(), next.end(), path[i + 1]), next.end())
                        << "from=" << from << " to=" << to << ": " << path[i] << " and "
                        << path[i + 1] << " are not friends";
                }
            }
        }
    }
}

// M-001-S3-yrcj keep: on seeded random graphs groups lists every user exactly once and no friendship crosses components
TEST(GraphProperty, M_001_S3_yrcj_groupsPartitionUsers) {
    for (std::uint32_t seed : kSeeds) {
        const RandomCase c = makeCase(seed);
        SCOPED_TRACE(traceOf(seed, c));
        TempDir dir;
        auto network = writeAndLoad(dir, c);
        ASSERT_EQ(network->numUsers(), c.users);

        const auto components = network->groups();
        constexpr std::size_t kUnseen = static_cast<std::size_t>(-1);
        std::vector<std::size_t> componentOf(c.users, kUnseen);
        for (std::size_t k = 0; k < components.size(); ++k) {
            EXPECT_FALSE(components[k].empty()) << "component " << k << " is empty";
            for (std::size_t id : components[k]) {
                ASSERT_LT(id, c.users) << "unknown id in component " << k;
                ASSERT_EQ(componentOf[id], kUnseen) << "id " << id << " listed twice";
                componentOf[id] = k;
            }
        }
        for (std::size_t id = 0; id < c.users; ++id) {
            EXPECT_NE(componentOf[id], kUnseen) << "id " << id << " missing from groups()";
        }
        for (const auto& [a, b] : c.edges) {
            EXPECT_EQ(componentOf[a], componentOf[b])
                << "friendship " << a << "-" << b << " joins two components";
        }
    }
}

}  // namespace
