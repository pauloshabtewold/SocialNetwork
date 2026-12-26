#ifndef GRAPHSTORE_TOOLS_BENCH_SEED_NETWORK_H
#define GRAPHSTORE_TOOLS_BENCH_SEED_NETWORK_H

// The seeded graph build shared by graphstore generate and
// graphstore_graph_bench, so one seed gives the same graph in both programs,
// and the friend record count both check it with.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <utility>
#include <vector>

#include "bench_data.h"
#include "graph/network.h"
#include "graph/user.h"
#include "storage/user_store.h"

namespace graphstore::benchdata {

// Rows are drawn in benchdata::prepareStore's call order, so a seed gives the
// same graph here as in graphstore_lookup and graphstore_read_threads.
// pre:  friendships <= users*(users-1)/2
// post: a Network of users users and friendships undirected friendships
inline Network seedNetwork(std::mt19937_64& rng, std::uint64_t users, std::uint64_t friendships) {
    std::vector<storage::UserRow> rows = makeUsers(rng, users);
    for (const auto& [a, b] : randomPairs(rng, users, friendships)) {
        rows[a].friends.push_back(b);
        rows[b].friends.push_back(a);
    }
    Network network;
    for (storage::UserRow& row : rows) {
        std::vector<std::size_t> friends(row.friends.begin(), row.friends.end());
        network.addUser(std::make_unique<User>(row.id, std::move(row.name), row.birthYear, row.zip,
                                               std::move(friends)));
    }
    return network;
}

// post: the friend list entries over all users; a friendship listed by both
//       users counts twice
inline std::uint64_t friendRecords(Network& network) {
    std::uint64_t records = 0;
    for (std::size_t id = 0; id < network.numUsers(); ++id) {
        records += network.getUser(id)->getFriends().size();
    }
    return records;
}

}  // namespace graphstore::benchdata

#endif
