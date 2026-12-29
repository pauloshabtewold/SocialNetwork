// graphstore_baseline: the warm lookups of graphstore_warm_lookup answered by
// two other engines, on the real built program.
//
//   graphstore_baseline <dir> --engine map|sqlite --users N --friendships M
//                       --lookups L --seed S
//   graphstore_baseline info
//
// Draws the rows, friendships and sample graphstore_warm_lookup draws for the
// same arguments (bench_data.h, in prepareStore's rng order) and hashes every
// answer the way bench_data.h runLookup hashes graphstore's, so equal hashes
// mean equal answers.
//   map     std::unordered_map of users and of ascending friend lists in
//           memory; isFriend is a binary search. Nothing is reopened or
//           cached, so no open or pools line is printed.
//   sqlite  <dir>/baseline.sqlite: users(id INTEGER PRIMARY KEY, name,
//           birth_year, zip) and friendships(user, friend) WITHOUT ROWID with
//           primary key (user, friend), holding both directions as graphstore
//           does; journal_mode=WAL and synchronous=FULL, SQLite's durable
//           mode, and mmap_size=0. The load is one transaction of prepared
//           inserts; the database is closed and reopened (timed), then its
//           page cache is set to the file size rounded up to KiB plus 1024
//           KiB, the same 1 MiB margin graphstore_warm_lookup gives its pools.
// Both engines print loaded and load lines, then one untimed pass of all
// three kinds, then per kind a warm line (each call timed) and a batch line
// (the loop timed once), in graphstore_warm_lookup's format.
//
// Exit codes: 0 done, 1 the batch pass gave other answers than the timed
// pass, 2 usage, 4 a file or SQLite error.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <sqlite3.h>

#include "bench_data.h"
#include "bench_stats.h"
#include "storage/user_store.h"

namespace {

using graphstore::benchdata::drawSample;
using graphstore::benchdata::Kind;
using graphstore::benchdata::kindName;
using graphstore::benchdata::makeUsers;
using graphstore::benchdata::microsSince;
using graphstore::benchdata::parseWhole;
using graphstore::benchdata::printInfo;
using graphstore::benchdata::randomPairs;
using graphstore::benchdata::ResultHash;
using graphstore::benchdata::Sample;
using graphstore::benchstats::nanosBetween;
using graphstore::benchstats::printSummary;
using graphstore::benchstats::summarize;
using graphstore::storage::UserRow;

constexpr int kExitMismatch = 1;
constexpr int kExitUsage = 2;
constexpr int kExitError = 4;

constexpr Kind kKinds[] = {Kind::FindUser, Kind::FriendsOf, Kind::IsFriend};

int fail(int code, const std::string& message) {
    std::cerr << "graphstore_baseline: " << message << "\n";
    return code;
}

// The usage line starts with "usage:", unlike the prefixed lines of fail.
int usage() {
    std::cerr << "usage: graphstore_baseline <dir> --engine map|sqlite --users N --friendships M "
                 "--lookups L --seed S | info\n";
    return kExitUsage;
}

struct Args {
    std::string dir;
    std::string engine;
    std::uint64_t users = 0;
    std::uint64_t friendships = 0;
    std::uint64_t lookups = 0;
    std::uint64_t seed = 0;
};

// post: every flag once, --engine map or sqlite, the sizes within
//       bench_data.h parseArgs's bounds; nothing otherwise
std::optional<Args> parseArgs(int argc, char** argv) {
    if (argc != 12) {
        return std::nullopt;
    }
    Args args;
    args.dir = argv[1];
    const char* flags[4] = {"--users", "--friendships", "--lookups", "--seed"};
    std::uint64_t* targets[4] = {&args.users, &args.friendships, &args.lookups, &args.seed};
    bool seen[4] = {false, false, false, false};
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::string text = argv[i + 1];
        if (flag == "--engine") {
            if (!args.engine.empty() || (text != "map" && text != "sqlite")) {
                return std::nullopt;
            }
            args.engine = text;
            continue;
        }
        const std::optional<std::uint64_t> value = parseWhole(text);
        bool matched = false;
        for (int f = 0; f < 4 && value; ++f) {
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
    if (args.engine.empty() || args.users == 0 || args.users > 0xFFFFFFFFu ||
        args.lookups == 0 || args.friendships > args.users * (args.users - 1) / 2) {
        return std::nullopt;
    }
    return args;
}

// The seeded data of one run: rows with friend lists in both directions.
struct Dataset {
    std::vector<UserRow> rows;
    std::size_t friendships = 0;
    Sample sample;
};

Dataset makeDataset(const Args& args) {
    Dataset data;
    std::mt19937_64 rng(args.seed);
    data.rows = makeUsers(rng, args.users);
    const auto pairs = randomPairs(rng, args.users, args.friendships);
    for (const auto& [a, b] : pairs) {
        data.rows[a].friends.push_back(b);
        data.rows[b].friends.push_back(a);
    }
    data.friendships = pairs.size();
    data.sample = drawSample(rng, args.lookups, args.users, pairs);
    return data;
}

// One engine's answers. lookup folds the answer of sample entry i of kind
// into hash exactly as bench_data.h runLookup does, and returns false on an
// engine error, which it prints.
class Engine {
public:
    Engine() = default;
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    virtual ~Engine() = default;

    virtual bool lookup(Kind kind, const Sample& sample, std::size_t i, ResultHash& hash) = 0;
};

// post: a findUser answer folded into hash in bench_data.h runLookup's field
//       order; nullptr is an absent user
void hashUser(ResultHash& hash, const UserRow* row) {
    hash.add(row != nullptr ? 1 : 0);
    if (row != nullptr) {
        hash.add(row->id);
        hash.add(row->birthYear);
        hash.add(row->zip);
        hash.add(row->name);
    }
}

// post: a friendsOf answer folded into hash as bench_data.h runLookup does:
//       the count, then each id in the given order
void hashFriends(ResultHash& hash, const std::vector<std::uint64_t>& friends) {
    hash.add(friends.size());
    for (std::uint64_t id : friends) {
        hash.add(id);
    }
}

class MapEngine : public Engine {
public:
    // post: the engine holds rows, after the loaded and load lines
    void load(const Dataset& data) {
        const auto started = std::chrono::steady_clock::now();
        std::uint64_t records = 0;
        users_.reserve(data.rows.size());
        friends_.reserve(data.rows.size());
        for (const UserRow& row : data.rows) {
            users_.emplace(row.id, UserRow{row.id, row.name, row.birthYear, row.zip, {}});
            std::vector<std::uint64_t> sorted = row.friends;
            std::sort(sorted.begin(), sorted.end());
            records += sorted.size();
            friends_.emplace(row.id, std::move(sorted));
        }
        const std::uint64_t loadUs = microsSince(started);
        std::cout << "loaded engine=map users=" << users_.size()
                  << " friendships=" << data.friendships << " friend_records=" << records << "\n"
                  << "load engine=map load_us=" << loadUs << "\n";
    }

    bool lookup(Kind kind, const Sample& sample, std::size_t i, ResultHash& hash) override {
        if (kind == Kind::FindUser) {
            const auto it = users_.find(sample.ids[i]);
            hashUser(hash, it == users_.end() ? nullptr : &it->second);
        } else if (kind == Kind::FriendsOf) {
            const auto it = friends_.find(sample.ids[i]);
            hashFriends(hash, it == friends_.end() ? kNone : it->second);
        } else {
            const auto it = friends_.find(sample.pairs[i].first);
            const bool present = it != friends_.end() &&
                                 std::binary_search(it->second.begin(), it->second.end(),
                                                    sample.pairs[i].second);
            hash.add(present ? 1 : 0);
        }
        return true;
    }

private:
    static inline const std::vector<std::uint64_t> kNone{};
    std::unordered_map<std::uint64_t, UserRow> users_;
    std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> friends_;
};

// A prepared statement, finalized when destroyed.
class Statement {
public:
    Statement() = default;
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    ~Statement() { sqlite3_finalize(stmt_); }

    sqlite3_stmt** out() { return &stmt_; }
    sqlite3_stmt* get() const { return stmt_; }
    void finalize() {
        sqlite3_finalize(stmt_);
        stmt_ = nullptr;
    }

private:
    sqlite3_stmt* stmt_ = nullptr;
};

class SqliteEngine : public Engine {
public:
    explicit SqliteEngine(std::string dir)
        : path_(dir + "/baseline.sqlite"), walPath_(path_ + "-wal") {}
    ~SqliteEngine() override { closeDb(); }

    // post: the database holds rows and is closed, after the loaded and load
    //       lines; false on an error, which is printed
    bool load(const Dataset& data) {
        if (!openDb() || !configure() ||
            !exec("CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT, birth_year INTEGER, "
                  "zip INTEGER)") ||
            !exec("CREATE TABLE friendships(user INTEGER, friend INTEGER, "
                  "PRIMARY KEY(user, friend)) WITHOUT ROWID")) {
            return false;
        }
        const auto started = std::chrono::steady_clock::now();
        const std::optional<std::uint64_t> records = insertRows(data);
        const std::uint64_t loadUs = microsSince(started);
        if (!records) {
            return false;
        }
        std::cout << "loaded engine=sqlite users=" << data.rows.size()
                  << " friendships=" << data.friendships << " friend_records=" << *records << "\n"
                  << "load engine=sqlite load_us=" << loadUs << "\n";
        return closeDb();
    }

    // post: the database reopened (timed) with a page cache that holds the
    //       whole file and the three lookups prepared, after the open and
    //       pools lines; false on an error, which is printed
    bool reopen() {
        const std::optional<std::uint64_t> dbBytes = fileBytes();
        if (!dbBytes) {
            return false;
        }
        // The reopen is timed through the first prepare, because SQLite
        // reads the schema lazily on the first statement.
        const auto started = std::chrono::steady_clock::now();
        if (!openDb() ||
            !prepare("SELECT id, name, birth_year, zip FROM users WHERE id = ?1", findUser_) ||
            !prepare("SELECT friend FROM friendships WHERE user = ?1 ORDER BY friend",
                     friendsOf_) ||
            !prepare("SELECT 1 FROM friendships WHERE user = ?1 AND friend = ?2", isFriend_)) {
            return false;
        }
        const std::uint64_t openUs = microsSince(started);
        // Negative cache_size is SQLite's KiB form.
        const std::uint64_t cacheKib = (*dbBytes + 1023) / 1024 + 1024;
        if (!configure() || !exec("PRAGMA cache_size=-" + std::to_string(cacheKib))) {
            return false;
        }
        std::cout << "open engine=sqlite open_us=" << openUs << "\n"
                  << "pools engine=sqlite db_bytes=" << *dbBytes << " cache_kib=" << cacheKib
                  << "\n";
        return true;
    }

    bool lookup(Kind kind, const Sample& sample, std::size_t i, ResultHash& hash) override {
        if (kind == Kind::FindUser) {
            return findUser(sample.ids[i], hash);
        }
        if (kind == Kind::FriendsOf) {
            return friendsOf(sample.ids[i], hash);
        }
        return isFriend(sample.pairs[i].first, sample.pairs[i].second, hash);
    }

private:
    // post: rows inserted in one committed transaction of prepared inserts,
    //       the friendship records counted; nothing on an error, which is
    //       printed. The statements are finalized on return, before any close.
    std::optional<std::uint64_t> insertRows(const Dataset& data) {
        Statement user;
        Statement friendship;
        if (!prepare("INSERT INTO users(id, name, birth_year, zip) VALUES(?1, ?2, ?3, ?4)",
                     user) ||
            !prepare("INSERT INTO friendships(user, friend) VALUES(?1, ?2)", friendship) ||
            !exec("BEGIN")) {
            return std::nullopt;
        }
        std::uint64_t records = 0;
        for (const UserRow& row : data.rows) {
            const bool inserted =
                bindInt(user, 1, row.id) &&
                check(sqlite3_bind_text(user.get(), 2, row.name.data(),
                                        static_cast<int>(row.name.size()), nullptr),
                      "bind") &&
                bindInt(user, 3, row.birthYear) && bindInt(user, 4, row.zip) && stepDone(user);
            if (!inserted) {
                return std::nullopt;
            }
            for (std::uint64_t other : row.friends) {
                if (!bindInt(friendship, 1, row.id) || !bindInt(friendship, 2, other) ||
                    !stepDone(friendship)) {
                    return std::nullopt;
                }
                ++records;
            }
        }
        if (!exec("COMMIT")) {
            return std::nullopt;
        }
        return records;
    }

    bool findUser(std::uint64_t id, ResultHash& hash) {
        sqlite3_stmt* s = findUser_.get();
        if (!check(sqlite3_reset(s), "reset") || !bindInt(findUser_, 1, id)) {
            return false;
        }
        const int rc = sqlite3_step(s);
        if (rc == SQLITE_DONE) {
            hashUser(hash, nullptr);
            return true;
        }
        if (rc != SQLITE_ROW) {
            return check(rc, "step");
        }
        // Column text before column bytes, the order SQLite documents.
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(s, 1));
        const auto length = static_cast<std::size_t>(sqlite3_column_bytes(s, 1));
        const UserRow row{columnU64(s, 0),
                          text == nullptr ? std::string() : std::string(text, length),
                          columnU64(s, 2), columnU64(s, 3), {}};
        hashUser(hash, &row);
        return true;
    }

    bool friendsOf(std::uint64_t id, ResultHash& hash) {
        sqlite3_stmt* s = friendsOf_.get();
        if (!check(sqlite3_reset(s), "reset") || !bindInt(friendsOf_, 1, id)) {
            return false;
        }
        friends_.clear();
        int rc = SQLITE_ROW;
        while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
            friends_.push_back(columnU64(s, 0));
        }
        if (rc != SQLITE_DONE) {
            return check(rc, "step");
        }
        hashFriends(hash, friends_);
        return true;
    }

    bool isFriend(std::uint64_t userId, std::uint64_t friendId, ResultHash& hash) {
        sqlite3_stmt* s = isFriend_.get();
        if (!check(sqlite3_reset(s), "reset") || !bindInt(isFriend_, 1, userId) ||
            !bindInt(isFriend_, 2, friendId)) {
            return false;
        }
        const int rc = sqlite3_step(s);
        if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
            return check(rc, "step");
        }
        hash.add(rc == SQLITE_ROW ? 1 : 0);
        return true;
    }

    static std::uint64_t columnU64(sqlite3_stmt* s, int column) {
        return static_cast<std::uint64_t>(sqlite3_column_int64(s, column));
    }

    // post: true for SQLITE_OK, else false with '<path>: <what>: <errmsg>'
    //       printed
    bool check(int rc, const std::string& what) {
        if (rc == SQLITE_OK) {
            return true;
        }
        const char* message = db_ != nullptr ? sqlite3_errmsg(db_) : sqlite3_errstr(rc);
        fail(kExitError, path_ + ": " + what + ": " + message);
        return false;
    }

    bool openDb() {
        const int rc =
            sqlite3_open_v2(path_.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                            nullptr);
        return check(rc, "open");
    }

    bool closeDb() {
        // sqlite3_close refuses a connection with unfinalized statements.
        findUser_.finalize();
        friendsOf_.finalize();
        isFriend_.finalize();
        if (db_ == nullptr) {
            return true;
        }
        const int rc = sqlite3_close(db_);
        const bool ok = check(rc, "close");
        db_ = nullptr;
        return ok;
    }

    // SQLite's durable mode, comparable to graphstore's sync before return;
    // no memory map, so reads go through SQLite's page cache as graphstore's
    // go through its pools.
    bool configure() {
        return setWalMode() && exec("PRAGMA synchronous=FULL") && exec("PRAGMA mmap_size=0");
    }

    // post: true when SQLite reports journal mode wal; otherwise false with
    //       the reported mode printed, since SQLite keeps the old mode with
    //       SQLITE_OK when WAL cannot be set
    bool setWalMode() {
        const char* sql = "PRAGMA journal_mode=WAL";
        Statement statement;
        if (!prepare(sql, statement)) {
            return false;
        }
        const int rc = sqlite3_step(statement.get());
        if (rc != SQLITE_ROW) {
            return check(rc == SQLITE_DONE ? SQLITE_MISUSE : rc, sql);
        }
        const unsigned char* text = sqlite3_column_text(statement.get(), 0);
        std::string mode = text != nullptr ? reinterpret_cast<const char*>(text) : "";
        std::string lower = mode;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower != "wal") {
            fail(kExitError, path_ + ": journal_mode is '" + mode + "', want wal");
            return false;
        }
        return true;
    }

    bool exec(const std::string& sql) {
        return check(sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, nullptr), sql);
    }

    bool prepare(const char* sql, Statement& statement) {
        return check(sqlite3_prepare_v2(db_, sql, -1, statement.out(), nullptr), sql);
    }

    bool bindInt(Statement& statement, int index, std::uint64_t value) {
        return check(sqlite3_bind_int64(statement.get(), index, static_cast<sqlite3_int64>(value)),
                     "bind");
    }

    bool stepDone(Statement& statement) {
        const int rc = sqlite3_step(statement.get());
        if (rc != SQLITE_DONE) {
            return check(rc == SQLITE_ROW ? SQLITE_MISUSE : rc, "step");
        }
        return check(sqlite3_reset(statement.get()), "reset");
    }

    // post: the size of the database file plus its log, 0 for a log that
    //       does not exist; nothing on an error, which is printed
    std::optional<std::uint64_t> fileBytes() {
        std::error_code error;
        const std::uintmax_t db = std::filesystem::file_size(path_, error);
        if (error) {
            fail(kExitError, path_ + ": cannot read file size: " + error.message());
            return std::nullopt;
        }
        std::uintmax_t wal = 0;
        if (std::filesystem::exists(walPath_, error)) {
            wal = std::filesystem::file_size(walPath_, error);
        }
        if (error) {
            fail(kExitError, walPath_ + ": cannot read file size: " + error.message());
            return std::nullopt;
        }
        return static_cast<std::uint64_t>(db + wal);
    }

    std::string path_;
    std::string walPath_;
    sqlite3* db_ = nullptr;
    Statement findUser_;
    Statement friendsOf_;
    Statement isFriend_;
    std::vector<std::uint64_t> friends_;
};

// post: the warm line and batch line of every kind after one untimed pass;
//       the exit code
int timeLookups(Engine& engine, const Args& args, const Sample& sample) {
    for (const Kind kind : kKinds) {
        ResultHash ignored;
        for (std::size_t i = 0; i < args.lookups; ++i) {
            if (!engine.lookup(kind, sample, i, ignored)) {
                return kExitError;
            }
        }
    }
    const std::string prefix = "engine=" + args.engine + " kind=";
    for (const Kind kind : kKinds) {
        std::vector<std::uint64_t> nanos;
        nanos.reserve(args.lookups);
        ResultHash timed;
        for (std::size_t i = 0; i < args.lookups; ++i) {
            const auto started = std::chrono::steady_clock::now();
            const bool ok = engine.lookup(kind, sample, i, timed);
            const auto stopped = std::chrono::steady_clock::now();
            if (!ok) {
                return kExitError;
            }
            nanos.push_back(nanosBetween(started, stopped));
        }
        printSummary(std::cout, "warm " + prefix + kindName(kind), summarize(std::move(nanos)));
        std::cout << " hash=" << timed.value() << "\n";
        ResultHash batch;
        const auto started = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < args.lookups; ++i) {
            if (!engine.lookup(kind, sample, i, batch)) {
                return kExitError;
            }
        }
        const std::uint64_t total = nanosBetween(started, std::chrono::steady_clock::now());
        std::cout << "batch " << prefix << kindName(kind) << " n=" << args.lookups
                  << " total_ns=" << total << " mean_ns=" << total / args.lookups << "\n";
        if (batch.value() != timed.value()) {
            return fail(kExitMismatch, std::string("the batch and timed passes of ") +
                                           kindName(kind) + " gave other answers");
        }
    }
    return 0;
}

int run(const Args& args) {
    const Dataset data = makeDataset(args);
    if (args.engine == "map") {
        MapEngine engine;
        engine.load(data);
        return timeLookups(engine, args, data.sample);
    }
    SqliteEngine engine(args.dir);
    if (!engine.load(data) || !engine.reopen()) {
        return kExitError;
    }
    return timeLookups(engine, args, data.sample);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "info") {
        printInfo();
        std::cout << "info sqlite_version=" << sqlite3_libversion() << "\n";
        return 0;
    }
    const std::optional<Args> args = parseArgs(argc, argv);
    return args ? run(*args) : usage();
}
