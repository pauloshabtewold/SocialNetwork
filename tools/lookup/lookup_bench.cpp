// graphstore_lookup: lookup time with and without the B+ tree index, on the
// real built program.
//
//   graphstore_lookup <dir> --users N --friendships M --lookups L --seed S
//   graphstore_lookup info
//
// Loads N users and M distinct undirected friendships (2M friendship
// records) into <dir>/store.gsdb with one DurableStore::replaceAll, closes
// and reopens the store, then answers the same seeded sample of L lookups of
// each kind (findUser, friendsOf, isFriend) once through the index and once
// by scanning the record pages, each run on a freshly reopened store. Every
// value is printed raw: per-lookup nanoseconds (min, median as the lower
// middle, p99, max, total) and the disk reads of the data and index buffer
// pools. Both paths must give the same answers: a hash of every result is
// compared per kind.
//
// Exit codes: 0 done, 1 the two paths disagree, 2 usage, 4 a store error.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "bench_data.h"
#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace {

using graphstore::benchdata::Args;
using graphstore::benchdata::drawSample;
using graphstore::benchdata::Kind;
using graphstore::benchdata::kindName;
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

int fail(int code, const std::string& message) {
    std::cerr << "graphstore_lookup: " << message << "\n";
    return code;
}

int usage() {
    return fail(kExitUsage,
                "usage: graphstore_lookup <dir> --users N --friendships M --lookups L --seed S "
                "| info");
}

// post: one lookup line for kind and path on a freshly opened store, and the
//       hash of its results; nothing on a store error, which is printed
std::optional<std::uint64_t> measure(const Args& args, const Sample& sample, Kind kind,
                                     LookupPath path) {
    auto opened = DurableStore::open(storePath(args.dir));
    if (!opened.ok()) {
        fail(kExitStoreError, opened.status().message());
        return std::nullopt;
    }
    DurableStore& store = *opened.value();
    const DurableStore::PoolStats before = store.poolStats();
    std::vector<std::uint64_t> nanos;
    nanos.reserve(args.lookups);
    ResultHash hash;
    for (std::size_t i = 0; i < args.lookups; ++i) {
        const auto started = std::chrono::steady_clock::now();
        const Status status = runLookup(store, kind, path, sample, i, hash);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        if (!status.ok()) {
            fail(kExitStoreError, status.message());
            return std::nullopt;
        }
        nanos.push_back(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
    }
    const DurableStore::PoolStats after = store.poolStats();
    const Status closed = store.close();
    if (!closed.ok()) {
        fail(kExitStoreError, closed.message());
        return std::nullopt;
    }
    std::uint64_t total = 0;
    for (std::uint64_t value : nanos) {
        total += value;
    }
    std::sort(nanos.begin(), nanos.end());
    const std::size_t n = nanos.size();
    // p99 is the value at index ceil(0.99 * n) - 1, in integer arithmetic.
    const std::size_t p99 = (99 * n + 99) / 100 - 1;
    std::cout << "lookup kind=" << kindName(kind)
              << " path=" << (path == LookupPath::Index ? "index" : "scan") << " n=" << n
              << " min_ns=" << nanos.front() << " median_ns=" << nanos[(n - 1) / 2]
              << " p99_ns=" << nanos[p99] << " max_ns=" << nanos.back() << " total_ns=" << total
              << " data_reads=" << after.data.diskReads - before.data.diskReads
              << " index_reads=" << after.index.diskReads - before.index.diskReads
              << " hash=" << hash.value() << "\n";
    return hash.value();
}

// post: a lookup line per kind and path and an agree line per kind; 0 when
//       both paths gave the same answers for every kind
int compareLookups(const Args& args, const Sample& sample) {
    bool allAgree = true;
    std::vector<std::pair<Kind, bool>> agreement;
    for (const Kind kind : {Kind::FindUser, Kind::FriendsOf, Kind::IsFriend}) {
        const std::optional<std::uint64_t> byIndex = measure(args, sample, kind, LookupPath::Index);
        if (!byIndex) {
            return kExitStoreError;
        }
        const std::optional<std::uint64_t> byScan = measure(args, sample, kind, LookupPath::Scan);
        if (!byScan) {
            return kExitStoreError;
        }
        agreement.emplace_back(kind, *byIndex == *byScan);
        allAgree = allAgree && *byIndex == *byScan;
    }
    for (const auto& [kind, equal] : agreement) {
        std::cout << "agree kind=" << kindName(kind) << " equal=" << (equal ? 1 : 0) << "\n";
    }
    if (!allAgree) {
        return fail(kExitDisagree, "the index and scan paths disagree");
    }
    return 0;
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
    return compareLookups(args, sample);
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
