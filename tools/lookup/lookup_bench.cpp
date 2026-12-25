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
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace {

using graphstore::storage::DurableStore;
using graphstore::storage::kPageSize;
using graphstore::storage::LookupPath;
using graphstore::storage::Status;
using graphstore::storage::UserRow;

constexpr int kExitDisagree = 1;
constexpr int kExitUsage = 2;
constexpr int kExitStoreError = 4;

struct Args {
    std::string dir;
    std::uint64_t users = 0;
    std::uint64_t friendships = 0;
    std::uint64_t lookups = 0;
    std::uint64_t seed = 0;
};

int fail(int code, const std::string& message) {
    std::cerr << "graphstore_lookup: " << message << "\n";
    return code;
}

int usage() {
    return fail(kExitUsage,
                "usage: graphstore_lookup <dir> --users N --friendships M --lookups L --seed S "
                "| info");
}

// post: the value of a string of decimal digits that fits u64, else nothing
std::optional<std::uint64_t> parseWhole(const std::string& text) {
    if (text.empty() || text.size() > 19 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return std::nullopt;
    }
    return std::stoull(text);
}

std::optional<Args> parseArgs(int argc, char** argv) {
    if (argc != 10) {
        return std::nullopt;
    }
    Args args;
    args.dir = argv[1];
    bool seen[4] = {false, false, false, false};
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::optional<std::uint64_t> value = parseWhole(argv[i + 1]);
        if (!value) {
            return std::nullopt;
        }
        const char* flags[4] = {"--users", "--friendships", "--lookups", "--seed"};
        std::uint64_t* targets[4] = {&args.users, &args.friendships, &args.lookups, &args.seed};
        bool matched = false;
        for (int f = 0; f < 4; ++f) {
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
    // Above 2^32 users the pair count would overflow u64; such a store would
    // not fit in memory anyway.
    if (args.users == 0 || args.users > 0xFFFFFFFFu || args.lookups == 0) {
        return std::nullopt;
    }
    const std::uint64_t maxPairs = args.users * (args.users - 1) / 2;
    if (args.friendships > maxPairs) {
        return std::nullopt;
    }
    return args;
}

// M distinct pairs (a < b): rejection sampling while the pairs are sparse;
// when M is more than half of all pairs, every pair is listed and the first
// M of a shuffle are kept, so neither loop runs unbounded.
std::vector<std::pair<std::uint64_t, std::uint64_t>> randomPairs(std::mt19937_64& rng,
                                                                 std::uint64_t users,
                                                                 std::uint64_t count) {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs;
    const std::uint64_t maxPairs = users * (users - 1) / 2;
    if (2 * count > maxPairs) {
        for (std::uint64_t a = 0; a < users; ++a) {
            for (std::uint64_t b = a + 1; b < users; ++b) {
                pairs.emplace_back(a, b);
            }
        }
        std::shuffle(pairs.begin(), pairs.end(), rng);
        pairs.resize(count);
        return pairs;
    }
    std::unordered_set<std::uint64_t> taken;
    while (pairs.size() < count) {
        std::uint64_t a = rng() % users;
        std::uint64_t b = rng() % users;
        if (a == b) {
            continue;
        }
        if (a > b) {
            std::swap(a, b);
        }
        if (taken.insert(a * users + b).second) {
            pairs.emplace_back(a, b);
        }
    }
    return pairs;
}

// 64-bit FNV-1a over every result, so the two paths are compared answer by
// answer without keeping the answers.
class ResultHash {
public:
    void add(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            addByte(static_cast<unsigned char>(value >> (8 * i)));
        }
    }
    void add(const std::string& text) {
        add(text.size());
        for (char c : text) {
            addByte(static_cast<unsigned char>(c));
        }
    }
    std::uint64_t value() const { return hash_; }

private:
    void addByte(unsigned char byte) {
        hash_ ^= byte;
        hash_ *= 0x100000001B3;
    }
    std::uint64_t hash_ = 0xCBF29CE484222325;
};

struct Sample {
    std::vector<std::uint64_t> ids;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs;
};

// Half of the pairs are existing friendships in a random direction, half are
// random pairs, so isFriend is timed on hits and on misses.
Sample drawSample(std::mt19937_64& rng, const Args& args,
                  const std::vector<std::pair<std::uint64_t, std::uint64_t>>& friendships) {
    Sample sample;
    for (std::uint64_t i = 0; i < args.lookups; ++i) {
        sample.ids.push_back(rng() % args.users);
    }
    for (std::uint64_t i = 0; i < args.lookups; ++i) {
        if (i % 2 == 0 && !friendships.empty()) {
            auto [a, b] = friendships[rng() % friendships.size()];
            if (rng() % 2 == 1) {
                std::swap(a, b);
            }
            sample.pairs.emplace_back(a, b);
        } else {
            sample.pairs.emplace_back(rng() % args.users, rng() % args.users);
        }
    }
    return sample;
}

enum class Kind { FindUser, FriendsOf, IsFriend };

const char* kindName(Kind kind) {
    switch (kind) {
        case Kind::FindUser: return "findUser";
        case Kind::FriendsOf: return "friendsOf";
        case Kind::IsFriend: return "isFriend";
    }
    return "unknown";
}

// post: the lookup's result folded into hash, or the store's error
Status runLookup(DurableStore& store, Kind kind, LookupPath path, const Sample& sample,
                 std::size_t i, ResultHash& hash) {
    if (kind == Kind::FindUser) {
        auto found = store.findUser(sample.ids[i], path);
        if (!found.ok()) {
            return found.status();
        }
        hash.add(found.value() ? 1 : 0);
        if (const std::optional<UserRow>& row = found.value()) {
            hash.add(row->id);
            hash.add(row->birthYear);
            hash.add(row->zip);
            hash.add(row->name);
        }
        return Status::okStatus();
    }
    if (kind == Kind::FriendsOf) {
        auto friends = store.friendsOf(sample.ids[i], path);
        if (!friends.ok()) {
            return friends.status();
        }
        hash.add(friends.value().size());
        for (std::uint64_t id : friends.value()) {
            hash.add(id);
        }
        return Status::okStatus();
    }
    auto present = store.isFriend(sample.pairs[i].first, sample.pairs[i].second, path);
    if (!present.ok()) {
        return present.status();
    }
    hash.add(present.value() ? 1 : 0);
    return Status::okStatus();
}

std::string storePath(const std::string& dir) {
    return dir + "/store.gsdb";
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

std::uint64_t microsSince(std::chrono::steady_clock::time_point started) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                          std::chrono::steady_clock::now() - started)
                                          .count());
}

std::vector<UserRow> makeUsers(std::mt19937_64& rng, std::uint64_t users) {
    std::vector<UserRow> rows;
    rows.reserve(users);
    for (std::uint64_t id = 0; id < users; ++id) {
        rows.push_back({id, "user " + std::to_string(id), 1940 + rng() % 70,
                        10000 + rng() % 90000, {}});
    }
    return rows;
}

// post: the store at path holds rows, written by one replaceAll and closed;
//       loadUs is the replaceAll time; 0 or the exit code of a store error
int loadStore(const std::string& path, const std::vector<UserRow>& rows, std::uint64_t& loadUs) {
    auto opened = DurableStore::open(path);
    if (!opened.ok()) {
        return fail(kExitStoreError, opened.status().message());
    }
    const auto started = std::chrono::steady_clock::now();
    const Status replaced = opened.value()->replaceAll(rows);
    loadUs = microsSince(started);
    if (!replaced.ok()) {
        return fail(kExitStoreError, replaced.message());
    }
    const Status closed = opened.value()->close();
    if (!closed.ok()) {
        return fail(kExitStoreError, closed.message());
    }
    return 0;
}

// post: the loaded line for a fresh open of the store at path, then the load
//       line with the replaceAll and open times; 0 or the exit code of a
//       store error
int reportLoaded(const std::string& path, std::size_t friendships, std::uint64_t loadUs) {
    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableStore::open(path);
    const std::uint64_t openUs = microsSince(started);
    if (!opened.ok()) {
        return fail(kExitStoreError, opened.status().message());
    }
    DurableStore& store = *opened.value();
    std::cout << "loaded users=" << store.userCount() << " friendships=" << friendships
              << " friend_records=" << store.friendRecordCount()
              << " data_pages=" << std::filesystem::file_size(path) / kPageSize
              << " index_pages=" << store.indexPageCount()
              << " index_rebuilt=" << store.lastRecovery().indexRebuilt << "\n"
              << "load load_us=" << loadUs << " open_us=" << openUs << "\n";
    const Status closed = store.close();
    if (!closed.ok()) {
        return fail(kExitStoreError, closed.message());
    }
    return 0;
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
    const Sample sample = drawSample(rng, args, friendships);

    const std::string path = storePath(args.dir);
    std::uint64_t loadUs = 0;
    int code = loadStore(path, rows, loadUs);
    if (code != 0) {
        return code;
    }
    rows.clear();
    code = reportLoaded(path, friendships.size(), loadUs);
    if (code != 0) {
        return code;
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
