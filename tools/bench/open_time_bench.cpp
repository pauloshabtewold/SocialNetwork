// graphstore_open_time: open time of a loaded store, clean and with a log to
// replay, and CRC32 throughput, on the real built program.
//
//   graphstore_open_time <dir> --users N --friendships M --seed S --ops R
//                        --repeats P --crc-bytes B
//   graphstore_open_time info
//
// Loads N users and M distinct undirected friendships drawn from seed S the
// way graphstore_lookup does into <dir>/store.gsdb and closes it. Then it
// times P opens of each kind, each followed by a close outside the timed
// region:
//   store-clean    DurableStore::open of the closed store
//   network-clean  DurableNetwork::open of the closed store, which also builds
//                  the in-memory graph
//   store-wal      DurableStore::open of a copy of a store left with R logged
//                  operations to replay
//   network-wal    DurableNetwork::open of such a copy
// The logged operations are the ones tools/bench/cli_recovery_time.sh sends:
// odd operations add a user, even ones befriend the two newest users. The
// handle that wrote them is dropped without close; its destructor writes
// nothing, so the files are what a kill -9 leaves, and they are copied once to
// <dir>/pristine and from there to one <dir>/work-<kind>-<r> per open. Each
// open line prints open_us, a wal line also the replay counters, and each kind
// ends with a summary line holding the lower-middle median. Last, P timed
// crc32() calls over B bytes from mt19937_64(S) print a crc32 line. Every
// value is printed raw; no engine phase timers are used, the whole open is
// timed.
//
// Exit codes: 0 done, 2 usage, 4 a store or file error.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "bench_data.h"
#include "bench_stats.h"
#include "db/durable_network.h"
#include "storage/crc32.h"
#include "storage/durable_store.h"
#include "storage/index_file.h"
#include "storage/recovery.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::benchdata::loadStore;
using graphstore::benchdata::makeUsers;
using graphstore::benchdata::microsSince;
using graphstore::benchdata::parseWhole;
using graphstore::benchdata::printInfo;
using graphstore::benchdata::randomPairs;
using graphstore::benchdata::reportLoaded;
using graphstore::benchdata::storePath;
using graphstore::benchstats::lowerMedian;
using graphstore::benchstats::nanosBetween;
using graphstore::benchstats::summarize;
using graphstore::storage::crc32;
using graphstore::storage::DurableStore;
using graphstore::storage::indexPathFor;
using graphstore::storage::RecoveryReport;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;

constexpr int kExitUsage = 2;
constexpr int kExitStoreError = 4;

// The log checkpoints before a write once it holds this many records
// (DurableOptions::checkpointRecords), so more operations would replay fewer
// records than were logged.
constexpr std::uint64_t kMaxOps = 4096;
constexpr std::uint64_t kMaxCrcBytes = std::uint64_t{1} << 30;

struct Args {
    std::string dir;
    std::uint64_t users = 0;
    std::uint64_t friendships = 0;
    std::uint64_t seed = 0;
    std::uint64_t ops = 0;
    std::uint64_t repeats = 0;
    std::uint64_t crcBytes = 0;
};

int fail(int code, const std::string& message) {
    std::cerr << "graphstore_open_time: " << message << "\n";
    return code;
}

int usage() {
    return fail(kExitUsage,
                "usage: graphstore_open_time <dir> --users N --friendships M --seed S --ops R "
                "--repeats P --crc-bytes B | info");
}

// post: every flag once with a decimal value, the bounds of the file comment
//       met; nothing otherwise
std::optional<Args> parseArgs(int argc, char** argv) {
    constexpr int kFlags = 6;
    if (argc != 2 + 2 * kFlags) {
        return std::nullopt;
    }
    Args args;
    args.dir = argv[1];
    const std::array<const char*, kFlags> flags = {"--users", "--friendships", "--seed",
                                                   "--ops",   "--repeats",     "--crc-bytes"};
    const std::array<std::uint64_t*, kFlags> targets = {&args.users,   &args.friendships,
                                                        &args.seed,    &args.ops,
                                                        &args.repeats, &args.crcBytes};
    std::array<bool, kFlags> seen{};
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::optional<std::uint64_t> value = parseWhole(argv[i + 1]);
        if (!value) {
            return std::nullopt;
        }
        bool matched = false;
        for (std::size_t f = 0; f < flags.size(); ++f) {
            if (flag == flags[f] && !seen[f]) {
                *targets[f] = *value;
                seen[f] = true;
                matched = true;
            }
        }
        if (!matched) {
            return std::nullopt;
        }
    }
    // Above 2^32 users the pair count would overflow u64.
    if (args.users == 0 || args.users > 0xFFFFFFFFu) {
        return std::nullopt;
    }
    if (args.friendships > args.users * (args.users - 1) / 2) {
        return std::nullopt;
    }
    if (args.ops == 0 || args.ops > kMaxOps || args.repeats == 0 || args.crcBytes == 0 ||
        args.crcBytes > kMaxCrcBytes) {
        return std::nullopt;
    }
    return args;
}

// post: the seeded store loaded at <dir>/store.gsdb and closed, after its
//       loaded and load lines; Ok or the store error
Status loadSeeded(const Args& args) {
    std::mt19937_64 rng(args.seed);
    std::vector<UserRow> rows = makeUsers(rng, args.users);
    const auto friendships = randomPairs(rng, args.users, args.friendships);
    for (const auto& [a, b] : friendships) {
        rows[a].friends.push_back(b);
        rows[b].friends.push_back(a);
    }
    const std::string path = storePath(args.dir);
    std::uint64_t loadUs = 0;
    const Status loaded = loadStore(path, rows, loadUs);
    if (!loaded.ok()) {
        return loaded;
    }
    rows.clear();
    return reportLoaded(path, friendships.size(), loadUs);
}

// One timed open: Ok with the open time and the replay report, or the error.
struct OpenResult {
    Status status = Status::okStatus();
    std::uint64_t openUs = 0;
    RecoveryReport report;
};

using Opener = std::function<OpenResult(const std::string& path)>;

// post: DurableStore::open of path timed, then closed outside the timed
//       region; the open or close error in status
OpenResult openStore(const std::string& path) {
    OpenResult result;
    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableStore::open(path);
    result.openUs = microsSince(started);
    if (!opened.ok()) {
        result.status = opened.status();
        return result;
    }
    result.report = opened.value()->lastRecovery();
    result.status = opened.value()->close();
    return result;
}

// post: as openStore, for DurableNetwork::open
OpenResult openNetwork(const std::string& path) {
    OpenResult result;
    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableNetwork::open(path);
    result.openUs = microsSince(started);
    if (!opened.ok()) {
        result.status = opened.status();
        return result;
    }
    result.report = opened.value()->recovery();
    result.status = opened.value()->close();
    return result;
}

// post: the open line of kind; wal kinds also print the replay counters
void printOpen(const std::string& kind, std::uint64_t repeat, const OpenResult& result,
               bool withReport) {
    std::cout << "open kind=" << kind << " repeat=" << repeat << " open_us=" << result.openUs;
    if (withReport) {
        const RecoveryReport& report = result.report;
        std::cout << " records_scanned=" << report.recordsScanned
                  << " images_applied=" << report.imagesApplied
                  << " images_skipped=" << report.imagesSkipped
                  << " index_images_applied=" << report.indexImagesApplied
                  << " index_rebuilt=" << report.indexRebuilt;
    }
    std::cout << "\n";
}

// post: Ok once the files of the store at from are copied into the directory
//       to, which is created; the lock file is not copied
Status copyStore(const std::string& from, const std::string& toDir) {
    std::error_code error;
    std::filesystem::create_directories(toDir, error);
    if (error) {
        return Status(StatusCode::IoError, toDir + ": cannot create: " + error.message());
    }
    const std::string to = storePath(toDir);
    for (const auto& [source, target] :
         {std::pair{from, to}, std::pair{walPathFor(from), walPathFor(to)},
          std::pair{indexPathFor(from), indexPathFor(to)}}) {
        std::filesystem::copy_file(source, target, error);
        if (error) {
            return Status(StatusCode::IoError,
                          source + ": cannot copy to " + target + ": " + error.message());
        }
    }
    return Status::okStatus();
}

// post: P opens of kind on the store at path (fresh copies of pristine when
//       pristine is set), each open line and then the summary line; Ok or
//       the first error
Status timeOpens(const Args& args, const std::string& kind, const Opener& opener,
                 const std::string& path, const std::optional<std::string>& pristine) {
    std::vector<std::uint64_t> micros;
    for (std::uint64_t r = 1; r <= args.repeats; ++r) {
        std::string target = path;
        if (pristine) {
            const std::string work = args.dir + "/work-" + kind + "-" + std::to_string(r);
            const Status copied = copyStore(*pristine, work);
            if (!copied.ok()) {
                return copied;
            }
            target = storePath(work);
        }
        const OpenResult result = opener(target);
        if (!result.status.ok()) {
            return result.status;
        }
        printOpen(kind, r, result, pristine.has_value());
        micros.push_back(result.openUs);
    }
    std::cout << "open kind=" << kind << " summary median_us=" << lowerMedian(std::move(micros))
              << "\n";
    return Status::okStatus();
}

// post: the store at path holds ops logged operations not yet checkpointed,
//       left as a kill -9 leaves it; Ok or the store error
Status logOperations(const std::string& path, std::uint64_t ops) {
    auto opened = DurableStore::open(path);
    if (!opened.ok()) {
        return opened.status();
    }
    DurableStore& store = *opened.value();
    const std::uint64_t loadedUsers = store.userCount();
    std::uint64_t added = 0;
    for (std::uint64_t i = 1; i <= ops; ++i) {
        Status status = Status::okStatus();
        if (i % 2 == 1) {
            status = store.addUser(
                {loadedUsers + added, "bench " + std::to_string(i), 1990, 10001, {}});
            ++added;
        } else {
            const std::uint64_t newest = loadedUsers + added - 1;
            const std::uint64_t previous = added >= 2 ? newest - 1 : 0;
            status = store.addFriendship(newest, previous);
        }
        if (!status.ok()) {
            return status;
        }
    }
    // Dropped without close; the destructor writes nothing, so the files stay
    // as a kill -9 after the last confirmed operation leaves them.
    opened.value().reset();
    return Status::okStatus();
}

// post: the crc32 line for repeats calls over bytes seeded bytes
void timeCrc32(const Args& args) {
    std::mt19937_64 rng(args.seed);
    std::vector<std::byte> buffer(args.crcBytes);
    for (std::size_t i = 0; i < buffer.size(); ++i) {
        buffer[i] = static_cast<std::byte>(rng() & 0xFF);
    }
    std::vector<std::uint64_t> nanos;
    std::uint32_t value = 0;
    for (std::uint64_t r = 0; r < args.repeats; ++r) {
        const auto started = std::chrono::steady_clock::now();
        value = crc32(std::span<const std::byte>(buffer));
        nanos.push_back(nanosBetween(started, std::chrono::steady_clock::now()));
    }
    const auto summary = summarize(std::move(nanos));
    const std::uint64_t perSec =
        summary.median == 0 ? 0 : args.crcBytes * 1000000000 / summary.median;
    std::cout << "crc32 bytes=" << args.crcBytes << " repeats=" << args.repeats
              << " min_ns=" << summary.min << " median_ns=" << summary.median
              << " max_ns=" << summary.max << " bytes_per_sec=" << perSec << " value=" << value
              << "\n";
}

Status runOpens(const Args& args) {
    const std::string path = storePath(args.dir);
    Status status = timeOpens(args, "store-clean", openStore, path, std::nullopt);
    if (status.ok()) {
        status = timeOpens(args, "network-clean", openNetwork, path, std::nullopt);
    }
    if (status.ok()) {
        status = logOperations(path, args.ops);
    }
    const std::string pristine = args.dir + "/pristine";
    if (status.ok()) {
        status = copyStore(path, pristine);
    }
    if (status.ok()) {
        status = timeOpens(args, "store-wal", openStore, path, storePath(pristine));
    }
    if (status.ok()) {
        status = timeOpens(args, "network-wal", openNetwork, path, storePath(pristine));
    }
    return status;
}

int run(const Args& args) {
    Status status = loadSeeded(args);
    if (status.ok()) {
        status = runOpens(args);
    }
    if (!status.ok()) {
        return fail(kExitStoreError, status.message());
    }
    timeCrc32(args);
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
