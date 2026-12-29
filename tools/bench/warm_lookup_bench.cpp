// graphstore_warm_lookup: index lookup time on a store whose pages are all in
// its buffer pools, on the real built program.
//
//   graphstore_warm_lookup <dir> --users N --friendships M --lookups L --seed S
//   graphstore_warm_lookup info
//
// Loads the same rows, friendships and sample of L lookups per kind as
// graphstore_lookup for the same arguments (bench_data.h prepareStore), then
// reopens the store with data and index pools of (file pages + 256) frames,
// so every page the run reads stays cached; the 256 frames are a margin over
// the exact page count, not room for growth, since the run only reads. One
// untimed pass of all three kinds loads the pages. Then each kind (findUser,
// friendsOf, isFriend) is timed once per call and once as a whole batch, on
// the index path and on one thread. A warm line prints the per-call
// nanoseconds (min, median as the lower middle, p99, max, total), the disk
// reads of both pools over the timed loop, which must be 0 for the run to be
// warm, and the hash of every result, which equals graphstore_lookup's
// index-path hash for the same arguments. A timer line prints the cost of an
// empty timed region, the floor under every per-call value.
//
// Exit codes: 0 done, 1 the batch pass gave other answers than the timed
// pass, 2 usage, 4 a store error.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "bench_data.h"
#include "bench_stats.h"
#include "storage/durable_store.h"
#include "storage/index_file.h"
#include "storage/page.h"
#include "storage/status.h"

namespace {

using graphstore::benchdata::Args;
using graphstore::benchdata::Kind;
using graphstore::benchdata::kindName;
using graphstore::benchdata::parseArgs;
using graphstore::benchdata::prepareStore;
using graphstore::benchdata::printInfo;
using graphstore::benchdata::ResultHash;
using graphstore::benchdata::runLookup;
using graphstore::benchdata::Sample;
using graphstore::benchdata::storePath;
using graphstore::benchstats::nanosBetween;
using graphstore::benchstats::pagesOf;
using graphstore::benchstats::printSummary;
using graphstore::benchstats::summarize;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::indexPathFor;
using graphstore::storage::kPageSize;
using graphstore::storage::LookupPath;
using graphstore::storage::Status;

constexpr int kExitMismatch = 1;
constexpr int kExitUsage = 2;
constexpr int kExitStoreError = 4;

// One MiB of frames per pool above the page count of its file.
constexpr std::uint64_t kSpareFrames = 256;

constexpr Kind kKinds[] = {Kind::FindUser, Kind::FriendsOf, Kind::IsFriend};

int fail(int code, const std::string& message) {
    std::cerr << "graphstore_warm_lookup: " << message << "\n";
    return code;
}

int usage() {
    return fail(kExitUsage,
                "usage: graphstore_warm_lookup <dir> --users N --friendships M --lookups L "
                "--seed S | info");
}

// post: the size of the file at path in bytes, or nothing with the error
//       printed
std::optional<std::uintmax_t> fileBytes(const std::string& path) {
    std::error_code error;
    const std::uintmax_t bytes = std::filesystem::file_size(path, error);
    if (error) {
        fail(kExitStoreError, path + ": cannot read file size: " + error.message());
        return std::nullopt;
    }
    return bytes;
}

// post: the store at dir reopened with pools that hold every page of its
//       data and index files, after the pools line; nothing on an error,
//       which is printed
std::unique_ptr<DurableStore> openWarm(const Args& args) {
    const std::string path = storePath(args.dir);
    const std::optional<std::uintmax_t> dataBytes = fileBytes(path);
    const std::optional<std::uintmax_t> indexBytes = fileBytes(indexPathFor(path));
    if (!dataBytes || !indexBytes) {
        return nullptr;
    }
    const std::uint64_t dataPages = pagesOf(*dataBytes);
    const std::uint64_t indexPages = pagesOf(*indexBytes);
    DurableOptions options;
    options.cacheBytes = (dataPages + kSpareFrames) * kPageSize;
    options.indexCacheBytes = (indexPages + kSpareFrames) * kPageSize;
    auto opened = DurableStore::open(path, options);
    if (!opened.ok()) {
        fail(kExitStoreError, opened.status().message());
        return nullptr;
    }
    std::cout << "pools data_pages=" << dataPages << " index_pages=" << indexPages
              << " data_frames=" << dataPages + kSpareFrames
              << " index_frames=" << indexPages + kSpareFrames << "\n";
    return std::move(opened).value();
}

// post: every lookup of the sample run once for each kind, results dropped;
//       Ok or the first store error
Status warmUp(DurableStore& store, const Args& args, const Sample& sample) {
    for (const Kind kind : kKinds) {
        ResultHash ignored;
        for (std::size_t i = 0; i < args.lookups; ++i) {
            const Status status = runLookup(store, kind, LookupPath::Index, sample, i, ignored);
            if (!status.ok()) {
                return status;
            }
        }
    }
    return Status::okStatus();
}

// post: the warm line of kind, each call timed alone; the hash of its
//       results, or nothing on a store error, which is printed
std::optional<std::uint64_t> timeEachCall(DurableStore& store, const Args& args,
                                          const Sample& sample, Kind kind) {
    const DurableStore::PoolStats before = store.poolStats();
    std::vector<std::uint64_t> nanos;
    nanos.reserve(args.lookups);
    ResultHash hash;
    for (std::size_t i = 0; i < args.lookups; ++i) {
        const auto started = std::chrono::steady_clock::now();
        const Status status = runLookup(store, kind, LookupPath::Index, sample, i, hash);
        const auto stopped = std::chrono::steady_clock::now();
        if (!status.ok()) {
            fail(kExitStoreError, status.message());
            return std::nullopt;
        }
        nanos.push_back(nanosBetween(started, stopped));
    }
    const DurableStore::PoolStats after = store.poolStats();
    printSummary(std::cout, std::string("warm engine=graphstore kind=") + kindName(kind),
                 summarize(std::move(nanos)));
    std::cout << " data_reads=" << after.data.diskReads - before.data.diskReads
              << " index_reads=" << after.index.diskReads - before.index.diskReads
              << " hash=" << hash.value() << "\n";
    return hash.value();
}

// post: the batch line of kind, the whole loop timed once; the hash of its
//       results, or nothing on a store error, which is printed
std::optional<std::uint64_t> timeBatch(DurableStore& store, const Args& args,
                                       const Sample& sample, Kind kind) {
    ResultHash hash;
    const auto started = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < args.lookups; ++i) {
        const Status status = runLookup(store, kind, LookupPath::Index, sample, i, hash);
        if (!status.ok()) {
            fail(kExitStoreError, status.message());
            return std::nullopt;
        }
    }
    const std::uint64_t total = nanosBetween(started, std::chrono::steady_clock::now());
    std::cout << "batch engine=graphstore kind=" << kindName(kind) << " n=" << args.lookups
              << " total_ns=" << total << " mean_ns=" << total / args.lookups << "\n";
    return hash.value();
}

// post: the timer line: median and p99 of lookups empty timed regions
void printTimer(std::uint64_t lookups) {
    std::vector<std::uint64_t> nanos;
    nanos.reserve(lookups);
    for (std::uint64_t i = 0; i < lookups; ++i) {
        const auto started = std::chrono::steady_clock::now();
        const auto stopped = std::chrono::steady_clock::now();
        nanos.push_back(nanosBetween(started, stopped));
    }
    const auto summary = summarize(std::move(nanos));
    std::cout << "timer n=" << lookups << " median_ns=" << summary.median
              << " p99_ns=" << summary.p99 << "\n";
}

int run(const Args& args) {
    Sample sample;
    const Status prepared = prepareStore(args, sample);
    if (!prepared.ok()) {
        return fail(kExitStoreError, prepared.message());
    }
    std::unique_ptr<DurableStore> store = openWarm(args);
    if (!store) {
        return kExitStoreError;
    }
    const Status warmed = warmUp(*store, args, sample);
    if (!warmed.ok()) {
        return fail(kExitStoreError, warmed.message());
    }
    for (const Kind kind : kKinds) {
        const std::optional<std::uint64_t> timed = timeEachCall(*store, args, sample, kind);
        if (!timed) {
            return kExitStoreError;
        }
        const std::optional<std::uint64_t> batch = timeBatch(*store, args, sample, kind);
        if (!batch) {
            return kExitStoreError;
        }
        if (*batch != *timed) {
            return fail(kExitMismatch, std::string("the batch and timed passes of ") +
                                           kindName(kind) + " gave other answers");
        }
    }
    printTimer(args.lookups);
    const Status closed = store->close();
    if (!closed.ok()) {
        return fail(kExitStoreError, closed.message());
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "info") {
        return printInfo();
    }
    const std::optional<Args> args = parseArgs(argc, argv);
    return args ? run(*args) : usage();
}
