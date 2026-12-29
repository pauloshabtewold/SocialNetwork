#ifndef GRAPHSTORE_TOOLS_LOOKUP_BENCH_DATA_H
#define GRAPHSTORE_TOOLS_LOOKUP_BENCH_DATA_H

// The data, sample and lookup code shared by graphstore_lookup and
// graphstore_read_threads, so one seed gives the same rows, pairs and sample
// in both programs.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace graphstore::benchdata {

using storage::DurableStore;
using storage::kPageSize;
using storage::LookupPath;
using storage::Status;
using storage::UserRow;

// The arguments of graphstore_lookup and graphstore_read_threads.
struct Args {
    std::string dir;
    std::uint64_t users = 0;
    std::uint64_t friendships = 0;
    std::uint64_t lookups = 0;
    std::uint64_t seed = 0;
};

// post: the value of a string of decimal digits that fits u64, else nothing
inline std::optional<std::uint64_t> parseWhole(const std::string& text) {
    if (text.empty() || text.size() > 19 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return std::nullopt;
    }
    return std::stoull(text);
}

inline std::optional<Args> parseArgs(int argc, char** argv) {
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
inline std::vector<std::pair<std::uint64_t, std::uint64_t>> randomPairs(std::mt19937_64& rng,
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
inline Sample drawSample(std::mt19937_64& rng, std::uint64_t lookups, std::uint64_t users,
                         const std::vector<std::pair<std::uint64_t, std::uint64_t>>& friendships) {
    Sample sample;
    for (std::uint64_t i = 0; i < lookups; ++i) {
        sample.ids.push_back(rng() % users);
    }
    for (std::uint64_t i = 0; i < lookups; ++i) {
        if (i % 2 == 0 && !friendships.empty()) {
            auto [a, b] = friendships[rng() % friendships.size()];
            if (rng() % 2 == 1) {
                std::swap(a, b);
            }
            sample.pairs.emplace_back(a, b);
        } else {
            sample.pairs.emplace_back(rng() % users, rng() % users);
        }
    }
    return sample;
}

enum class Kind { FindUser, FriendsOf, IsFriend };

inline const char* kindName(Kind kind) {
    switch (kind) {
        case Kind::FindUser: return "findUser";
        case Kind::FriendsOf: return "friendsOf";
        case Kind::IsFriend: return "isFriend";
    }
    return "unknown";
}

// post: the lookup's result folded into hash, or the store's error
inline Status runLookup(DurableStore& store, Kind kind, LookupPath path, const Sample& sample,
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

inline std::string storePath(const std::string& dir) {
    return dir + "/store.gsdb";
}

inline std::uint64_t microsSince(std::chrono::steady_clock::time_point started) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                          std::chrono::steady_clock::now() - started)
                                          .count());
}

inline std::vector<UserRow> makeUsers(std::mt19937_64& rng, std::uint64_t users) {
    std::vector<UserRow> rows;
    rows.reserve(users);
    for (std::uint64_t id = 0; id < users; ++id) {
        rows.push_back({id, "user " + std::to_string(id), 1940 + rng() % 70,
                        10000 + rng() % 90000, {}});
    }
    return rows;
}

// post: the store at path holds rows, written by one replaceAll and closed;
//       loadUs is the replaceAll time; Ok or the store error
inline Status loadStore(const std::string& path, const std::vector<UserRow>& rows,
                        std::uint64_t& loadUs) {
    auto opened = DurableStore::open(path);
    if (!opened.ok()) {
        return opened.status();
    }
    const auto started = std::chrono::steady_clock::now();
    const Status replaced = opened.value()->replaceAll(rows);
    loadUs = microsSince(started);
    if (!replaced.ok()) {
        return replaced;
    }
    return opened.value()->close();
}

// post: the loaded line for a fresh open of the store at path, then the load
//       line with the replaceAll and open times; Ok or the store error
inline Status reportLoaded(const std::string& path, std::size_t friendships,
                           std::uint64_t loadUs) {
    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableStore::open(path);
    const std::uint64_t openUs = microsSince(started);
    if (!opened.ok()) {
        return opened.status();
    }
    DurableStore& store = *opened.value();
    std::error_code sizeError;
    const std::uintmax_t dataBytes = std::filesystem::file_size(path, sizeError);
    if (sizeError) {
        return Status(storage::StatusCode::IoError,
                      path + ": cannot read file size: " + sizeError.message());
    }
    std::cout << "loaded users=" << store.userCount() << " friendships=" << friendships
              << " friend_records=" << store.friendRecordCount()
              << " data_pages=" << dataBytes / kPageSize
              << " index_pages=" << store.indexPageCount()
              << " index_rebuilt=" << store.lastRecovery().indexRebuilt << "\n"
              << "load load_us=" << loadUs << " open_us=" << openUs << "\n";
    return store.close();
}

// post: the seeded store loaded at dir and reported, and sample holding the
//       seeded lookups; Ok or the store error
inline Status prepareStore(const Args& args, Sample& sample) {
    std::mt19937_64 rng(args.seed);
    std::vector<UserRow> rows = makeUsers(rng, args.users);
    const auto friendships = randomPairs(rng, args.users, args.friendships);
    for (const auto& [a, b] : friendships) {
        rows[a].friends.push_back(b);
        rows[b].friends.push_back(a);
    }
    sample = drawSample(rng, args.lookups, args.users, friendships);

    const std::string path = storePath(args.dir);
    std::uint64_t loadUs = 0;
    const Status loaded = loadStore(path, rows, loadUs);
    if (!loaded.ok()) {
        return loaded;
    }
    rows.clear();
    return reportLoaded(path, friendships.size(), loadUs);
}

// post: the info lines of a bench program, from the build values its target
//       defines; returns 0
inline int printInfo() {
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

}  // namespace graphstore::benchdata

#endif
