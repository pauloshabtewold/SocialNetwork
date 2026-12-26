// graphstore_read_threads: read speed with 1, 2, 4 and 8 threads on one
// shared store, on the real built program.
//
//   graphstore_read_threads <dir> --users N --friendships M --lookups L --seed S
//   graphstore_read_threads info
//
// Loads the store exactly as graphstore_lookup does and draws the same seeded
// sample. For each thread count T it reopens the store with the default
// options, splits lookup i (kind i mod 3: findUser, friendsOf, isFriend, all
// through the index) to thread i mod T, starts the threads together and
// prints one read line. Every thread count answers the same L questions, so
// an order-free sum of per-lookup hashes must be equal for all four.
//
// Formulas, all integer division done here so every quoted number is printed
// raw: lookups_per_sec = L * 1000000000 / wall_ns, with wall_ns from the start
// release to the last join; median is the sorted per-lookup time at index
// (n - 1) / 2 and p99 the one at (99n + 99) / 100 - 1 over all threads;
// permille = lookups_per_sec(T) * 1000 / lookups_per_sec(1).
//
// Exit codes: 0 done, 1 the thread counts disagree, 2 usage, 4 a store error.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <latch>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "bench_data.h"
#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace {

using graphstore::benchdata::Args;
using graphstore::benchdata::drawSample;
using graphstore::benchdata::Kind;
using graphstore::benchdata::loadStore;
using graphstore::benchdata::makeUsers;
using graphstore::benchdata::parseArgs;
using graphstore::benchdata::randomPairs;
using graphstore::benchdata::reportLoaded;
using graphstore::benchdata::ResultHash;
using graphstore::benchdata::runLookup;
using graphstore::benchdata::Sample;
using graphstore::benchdata::storePath;
using graphstore::storage::DurableStore;
using graphstore::storage::LookupPath;
using graphstore::storage::Status;
using graphstore::storage::UserRow;

constexpr int kExitDisagree = 1;
constexpr int kExitUsage = 2;
constexpr int kExitStoreError = 4;

constexpr std::array<std::uint64_t, 4> kThreadCounts{1, 2, 4, 8};
constexpr std::array<Kind, 3> kKinds{Kind::FindUser, Kind::FriendsOf, Kind::IsFriend};

int fail(int code, const std::string& message) {
    std::cerr << "graphstore_read_threads: " << message << "\n";
    return code;
}

int usage() {
    return fail(kExitUsage,
                "usage: graphstore_read_threads <dir> --users N --friendships M --lookups L "
                "--seed S | info");
}

struct ThreadRun {
    std::uint64_t lookupsPerSec = 0;
    std::uint64_t hash = 0;
};

// What one reader thread measured: per-lookup times, the wrapping sum of its
// per-lookup hashes and the first store error.
struct ReaderResult {
    std::vector<std::uint64_t> nanos;
    std::uint64_t hashSum = 0;
    std::optional<std::string> error;
};

void readLookups(DurableStore& store, const Sample& sample, std::uint64_t lookups,
                 std::uint64_t threads, std::uint64_t t, std::latch& go, ReaderResult& out) {
    go.wait();
    for (std::uint64_t i = t; i < lookups; i += threads) {
        ResultHash hash;
        hash.add(i);
        const auto started = std::chrono::steady_clock::now();
        const Status status =
            runLookup(store, kKinds[i % kKinds.size()], LookupPath::Index, sample, i, hash);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        if (!status.ok()) {
            out.error = status.message();
            return;
        }
        out.nanos.push_back(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
        out.hashSum += hash.value();
    }
}

// post: the per-lookup times of every reader, sorted, and their hash sum
std::pair<std::vector<std::uint64_t>, std::uint64_t> merge(
    const std::vector<ReaderResult>& results) {
    std::vector<std::uint64_t> nanos;
    std::uint64_t hash = 0;
    for (const ReaderResult& result : results) {
        nanos.insert(nanos.end(), result.nanos.begin(), result.nanos.end());
        hash += result.hashSum;
    }
    std::sort(nanos.begin(), nanos.end());
    return {std::move(nanos), hash};
}

// post: one read line for threads reader threads on a freshly opened store;
//       nothing on a store error, which is printed
std::optional<ThreadRun> measureThreads(const Args& args, const Sample& sample,
                                        std::uint64_t threads) {
    auto opened = DurableStore::open(storePath(args.dir));
    if (!opened.ok()) {
        fail(kExitStoreError, opened.status().message());
        return std::nullopt;
    }
    DurableStore& store = *opened.value();
    const DurableStore::PoolStats before = store.poolStats();
    std::vector<ReaderResult> results(threads);
    std::latch go(1);
    std::vector<std::thread> readers;
    for (std::uint64_t t = 0; t < threads; ++t) {
        readers.emplace_back(readLookups, std::ref(store), std::cref(sample), args.lookups,
                             threads, t, std::ref(go), std::ref(results[t]));
    }
    const auto started = std::chrono::steady_clock::now();
    go.count_down();
    for (std::thread& reader : readers) {
        reader.join();
    }
    const auto wall = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                             started)
            .count());
    for (const ReaderResult& result : results) {
        if (result.error) {
            fail(kExitStoreError, *result.error);
            return std::nullopt;
        }
    }
    const DurableStore::PoolStats after = store.poolStats();
    const Status closed = store.close();
    if (!closed.ok()) {
        fail(kExitStoreError, closed.message());
        return std::nullopt;
    }
    const auto [nanos, hash] = merge(results);
    const std::size_t n = nanos.size();
    const std::uint64_t perSec = args.lookups * 1000000000 / std::max<std::uint64_t>(wall, 1);
    std::cout << "read threads=" << threads << " lookups=" << n << " wall_ns=" << wall
              << " lookups_per_sec=" << perSec << " min_ns=" << nanos.front()
              << " median_ns=" << nanos[(n - 1) / 2]
              << " p99_ns=" << nanos[(99 * n + 99) / 100 - 1] << " max_ns=" << nanos.back()
              << " data_reads=" << after.data.diskReads - before.data.diskReads
              << " index_reads=" << after.index.diskReads - before.index.diskReads
              << " hash=" << hash << "\n";
    return ThreadRun{perSec, hash};
}

// post: a read line per thread count, the scale lines and the agree line; 0
//       when every thread count gave the same hash
int compareThreadCounts(const Args& args, const Sample& sample) {
    std::vector<ThreadRun> runs;
    for (const std::uint64_t threads : kThreadCounts) {
        const std::optional<ThreadRun> measured = measureThreads(args, sample, threads);
        if (!measured) {
            return kExitStoreError;
        }
        runs.push_back(*measured);
    }
    for (std::size_t i = 1; i < runs.size(); ++i) {
        const std::uint64_t base = std::max<std::uint64_t>(runs.front().lookupsPerSec, 1);
        std::cout << "scale threads=" << kThreadCounts[i]
                  << " permille=" << runs[i].lookupsPerSec * 1000 / base << "\n";
    }
    const bool equal = std::all_of(runs.begin(), runs.end(), [&](const ThreadRun& measured) {
        return measured.hash == runs.front().hash;
    });
    std::cout << "agree equal=" << (equal ? 1 : 0) << "\n";
    return equal ? 0 : fail(kExitDisagree, "the thread counts disagree");
}

int run(const Args& args) {
    std::mt19937_64 rng(args.seed);
    std::vector<UserRow> rows = makeUsers(rng, args.users);
    const auto friendships = randomPairs(rng, args.users, args.friendships);
    for (const auto& [a, b] : friendships) {
        rows[a].friends.push_back(b);
        rows[b].friends.push_back(a);
    }
    const Sample sample = drawSample(rng, args.lookups, args.users, friendships);

    const std::string path = storePath(args.dir);
    std::uint64_t loadUs = 0;
    const Status loaded = loadStore(path, rows, loadUs);
    if (!loaded.ok()) {
        return fail(kExitStoreError, loaded.message());
    }
    rows.clear();
    const Status reported = reportLoaded(path, friendships.size(), loadUs);
    if (!reported.ok()) {
        return fail(kExitStoreError, reported.message());
    }
    return compareThreadCounts(args, sample);
}

int infoMode() {
    const std::string sanitizers = GRAPHSTORE_SANITIZE_LIST;
#if defined(NDEBUG)
    const char* ndebug = "yes";
#else
    const char* ndebug = "no";
#endif
    std::cout << "info compiler=" << __VERSION__ << "\n"
              << "info build_type=" << GRAPHSTORE_BUILD_TYPE << "\n"
              << "info sanitizers=" << (sanitizers.empty() ? "none" : sanitizers) << "\n"
              << "info ndebug=" << ndebug << "\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "info") {
        return infoMode();
    }
    const std::optional<Args> args = parseArgs(argc, argv);
    return args ? run(*args) : usage();
}
