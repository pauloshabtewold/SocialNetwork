// graphstore_graph_bench: graph query time on a real durable store.
//
//   graphstore_graph_bench <dir> --users N --friendships M --queries Q
//                          --slow-queries K --seed S
//   graphstore_graph_bench info
//
// Draws N users and M distinct undirected friendships from seed S the way
// graphstore_lookup does, stores them in <dir>/store.gsdb with
// DurableNetwork::replaceWith, closes it and times a fresh open. Then it
// times Q shortestPath calls on seeded (from, to) pairs, Q groups calls, K
// suggestFriends calls on seeded ids and K distanceUser(from, to, 2) calls on
// the first K pairs. Each timed region holds only the query call and the move
// of its answer into a local declared before the clock starts; hashing the
// answer and freeing it happen after the clock stops. suggestFriends and
// distanceUser run one breadth-first search per user, so K is kept apart from
// Q and may be 0. Every value is printed raw, with a hash of every answer so
// two runs can be compared.
//
// Exit codes: 0 done, 2 usage, 4 a store error or a reopened store whose
// friend records are not twice the friendships drawn.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "bench_data.h"
#include "db/durable_network.h"
#include "graph/network.h"
#include "graph/user.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::benchdata::microsSince;
using graphstore::benchdata::parseWhole;
using graphstore::benchdata::ResultHash;
using graphstore::benchdata::storePath;
using graphstore::storage::Status;
using graphstore::storage::UserRow;

constexpr int kExitUsage = 2;
constexpr int kExitStoreError = 4;

struct Args {
    std::string dir;
    std::uint64_t users = 0;
    std::uint64_t friendships = 0;
    std::uint64_t queries = 0;
    std::uint64_t slowQueries = 0;
    std::uint64_t seed = 0;
};

int fail(int code, const std::string& message) {
    std::cerr << "graphstore_graph_bench: " << message << "\n";
    return code;
}

int usage() {
    return fail(kExitUsage,
                "usage: graphstore_graph_bench <dir> --users N --friendships M --queries Q "
                "--slow-queries K --seed S | info");
}

// The bounds are graphstore_lookup's, plus Q >= 1 so every query line has a
// min, median and p99, and K <= Q because distanceUser runs over the first K
// of the Q pairs. K may exceed N: who ids are drawn with replacement.
std::optional<Args> parseArgs(int argc, char** argv) {
    if (argc != 12) {
        return std::nullopt;
    }
    Args args;
    args.dir = argv[1];
    const char* flags[5] = {"--users", "--friendships", "--queries", "--slow-queries", "--seed"};
    std::uint64_t* targets[5] = {&args.users, &args.friendships, &args.queries,
                                 &args.slowQueries, &args.seed};
    bool seen[5] = {false, false, false, false, false};
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::optional<std::uint64_t> value = parseWhole(argv[i + 1]);
        bool matched = false;
        for (int f = 0; f < 5; ++f) {
            if (value && flag == flags[f] && !seen[f]) {
                *targets[f] = *value;
                seen[f] = true;
                matched = true;
            }
        }
        if (!matched) {
            return std::nullopt;
        }
    }
    if (args.users == 0 || args.users > 0xFFFFFFFFu || args.queries == 0 ||
        args.slowQueries > args.queries) {
        return std::nullopt;
    }
    if (args.friendships > args.users * (args.users - 1) / 2) {
        return std::nullopt;
    }
    return args;
}

// Per-call nanoseconds of one query kind, with the hash of its answers. time
// reads the clock just before and just after call, so call holds only the
// query and the store of its answer.
struct Timings {
    std::vector<std::uint64_t> nanos;
    ResultHash hash;

    template <typename Call>
    void time(Call&& call) {
        const auto started = std::chrono::steady_clock::now();
        call();
        nanos.push_back(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started)
                .count()));
    }
};

// The count goes in first, so two answers that split the same ids differently
// hash differently.
void addIds(ResultHash& hash, const std::vector<std::size_t>& ids) {
    hash.add(ids.size());
    for (const std::size_t id : ids) {
        hash.add(id);
    }
}

// The statistics of graphstore_lookup: lower-middle median and the value at
// index ceil(99n/100)-1 as p99, in integer arithmetic. Prints nothing for
// n = 0.
void printQuery(const char* kind, Timings& timings) {
    std::vector<std::uint64_t>& nanos = timings.nanos;
    if (nanos.empty()) {
        return;
    }
    std::uint64_t total = 0;
    for (const std::uint64_t value : nanos) {
        total += value;
    }
    std::sort(nanos.begin(), nanos.end());
    const std::size_t n = nanos.size();
    const std::size_t p99 = (99 * n + 99) / 100 - 1;
    std::cout << "query kind=" << kind << " n=" << n << " min_ns=" << nanos.front()
              << " median_ns=" << nanos[(n - 1) / 2] << " p99_ns=" << nanos[p99]
              << " max_ns=" << nanos.back() << " total_ns=" << total
              << " hash=" << timings.hash.value() << "\n";
}

// Rows in benchdata::prepareStore's call order, so a seed gives the same
// graph as in graphstore_lookup and graphstore generate.
Network makeNetwork(std::mt19937_64& rng, const Args& args) {
    std::vector<UserRow> rows = graphstore::benchdata::makeUsers(rng, args.users);
    for (const auto& [a, b] : graphstore::benchdata::randomPairs(rng, args.users, args.friendships)) {
        rows[a].friends.push_back(b);
        rows[b].friends.push_back(a);
    }
    Network network;
    for (UserRow& row : rows) {
        std::vector<std::size_t> friends(row.friends.begin(), row.friends.end());
        network.addUser(std::make_unique<User>(row.id, std::move(row.name), row.birthYear, row.zip,
                                               std::move(friends)));
    }
    return network;
}

// post: the store at path holds network and is closed, so the open that run
//       times starts from disk
Status loadStore(const std::string& path, Network network) {
    auto opened = DurableNetwork::open(path);
    if (!opened.ok()) {
        return opened.status();
    }
    const Status replaced = opened.value()->replaceWith(std::move(network));
    if (!replaced.ok()) {
        return replaced;
    }
    return opened.value()->close();
}

// Draws every pair and id from rng before timing, so no draw is inside a
// timed call.
void runQueries(DurableNetwork& net, std::mt19937_64& rng, const Args& args) {
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    for (std::uint64_t i = 0; i < args.queries; ++i) {
        const std::size_t from = rng() % args.users;
        pairs.emplace_back(from, rng() % args.users);
    }
    std::vector<std::size_t> whos;
    for (std::uint64_t i = 0; i < args.slowQueries; ++i) {
        whos.push_back(rng() % args.users);
    }

    // Each answer goes into a local made empty in its loop body, so the
    // timed move frees nothing; the local is destroyed after the hash.
    Timings path;
    for (const auto& [from, to] : pairs) {
        std::vector<std::size_t> found;
        path.time([&] { found = net.shortestPath(from, to); });
        addIds(path.hash, found);
    }
    printQuery("path", path);

    Timings groups;
    for (std::uint64_t i = 0; i < args.queries; ++i) {
        std::vector<std::vector<std::size_t>> found;
        groups.time([&] { found = net.groups(); });
        groups.hash.add(found.size());
        for (const auto& group : found) {
            addIds(groups.hash, group);
        }
    }
    printQuery("groups", groups);

    Timings suggest;
    for (const std::size_t who : whos) {
        std::size_t score = 0;
        std::vector<std::size_t> found;
        suggest.time([&] { found = net.suggestFriends(who, score); });
        addIds(suggest.hash, found);
        suggest.hash.add(score);
    }
    printQuery("suggest", suggest);

    Timings distance;
    for (std::uint64_t i = 0; i < args.slowQueries; ++i) {
        std::size_t to = 0;
        std::vector<std::size_t> found;
        distance.time([&] { found = net.distanceUser(pairs[i].first, to, 2); });
        addIds(distance.hash, found);
        distance.hash.add(to);
    }
    printQuery("distance", distance);
}

int run(const Args& args) {
    std::mt19937_64 rng(args.seed);
    Network network = makeNetwork(rng, args);
    const std::string path = storePath(args.dir);
    const Status loaded = loadStore(path, std::move(network));
    if (!loaded.ok()) {
        return fail(kExitStoreError, loaded.message());
    }

    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableNetwork::open(path);
    const std::uint64_t openUs = microsSince(started);
    if (!opened.ok()) {
        return fail(kExitStoreError, opened.status().message());
    }
    DurableNetwork& net = *opened.value();
    std::uint64_t records = 0;
    for (std::size_t id = 0; id < net.numUsers(); ++id) {
        records += net.network().getUser(id)->getFriends().size();
    }
    // The loaded line prints the friendships drawn, so it is printed only
    // when the reopened store holds both records of each of them.
    if (records != 2 * args.friendships) {
        const Status closed = net.close();
        if (!closed.ok()) {
            fail(kExitStoreError, closed.message());
        }
        return fail(kExitStoreError, "reopened store holds " + std::to_string(records) +
                                         " friend records, expected " +
                                         std::to_string(2 * args.friendships));
    }
    std::cout << "loaded users=" << net.numUsers() << " friendships=" << args.friendships
              << " friend_records=" << records << "\n"
              << "open open_us=" << openUs << "\n";
    runQueries(net, rng, args);
    const Status closed = net.close();
    if (!closed.ok()) {
        return fail(kExitStoreError, closed.message());
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "info") {
        return graphstore::benchdata::printInfo();
    }
    const std::optional<Args> args = parseArgs(argc, argv);
    return args ? run(*args) : usage();
}
