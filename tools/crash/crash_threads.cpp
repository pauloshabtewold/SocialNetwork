// graphstore_crash write-threads and verify-threads: the kill -9 proof with
// several writer threads and reader threads on one DurableNetwork.
//
//   graphstore_crash write-threads <dir> --seed S --writers W --readers R
//                    [--checkpoint-records N] [--max-ops M]
//   graphstore_crash verify-threads <dir> --writers W
//
// Writer t logs to <dir>/ops-<t>.log in the ops.log line format. Only writer
// 0 adds users, so a user's id is known when its attempt is logged, and
// writer t changes only friendships (a, b) with a < b and (a + b) mod W == t.
// Each log then has at most one attempt in flight, that attempt touches only
// its own user or pair, so verify-threads resolves it alone, and the
// confirmed ops of different logs commute.
//
// <dir>/writers records the W of the run that created the logs. The pair
// partition changes with W, so both modes refuse another W, logs with no
// recorded W, or an ops-<t>.log with t >= W, before touching any file.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "crash_model.h"
#include "db/durable_network.h"
#include "storage/durable_store.h"
#include "storage/status.h"

namespace graphstore::crashtool {

namespace {

using storage::DurableOptions;

constexpr std::uint64_t kMaxThreads = 8;
// Every 32nd reader pass also runs verifyIndex, which reads every page of
// both files; running it on every pass would make the readers mostly verify.
constexpr std::uint64_t kVerifyEvery = 32;

using Pair = std::pair<std::uint64_t, std::uint64_t>;

struct ThreadArgs {
    std::string dir;
    std::uint64_t seed = 0;
    std::uint64_t writers = 0;
    std::uint64_t readers = 0;
    std::uint64_t checkpointRecords = DurableOptions{}.checkpointRecords;
    std::optional<std::uint64_t> maxOps;
};

int threadsUsage() {
    return fail(kExitUsage,
                "usage: graphstore_crash write-threads <dir> --seed S --writers W --readers R "
                "[--checkpoint-records N] [--max-ops M] | verify-threads <dir> --writers W "
                "(W 1 to 8, R 0 to 8)");
}

bool setFlag(ThreadArgs& args, const std::string& flag, std::uint64_t value) {
    if (flag == "--seed") {
        args.seed = value;
    } else if (flag == "--writers") {
        args.writers = value;
    } else if (flag == "--readers") {
        args.readers = value;
    } else if (flag == "--checkpoint-records") {
        args.checkpointRecords = value;
    } else if (flag == "--max-ops") {
        args.maxOps = value;
    } else {
        return false;
    }
    return true;
}

// post: the arguments after <mode> <dir> when every flag is in required or
//       allowed, appears once and holds a whole number, and every flag in
//       required is given
std::optional<ThreadArgs> parseThreadArgs(int argc, char** argv,
                                          const std::vector<std::string>& required,
                                          const std::vector<std::string>& allowed) {
    if (argc < 3 || argc % 2 == 0) {
        return std::nullopt;
    }
    ThreadArgs args;
    args.dir = argv[2];
    std::set<std::string> seen;
    for (int i = 3; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::optional<std::uint64_t> value = parseCount(argv[i + 1]);
        const bool known = std::find(required.begin(), required.end(), flag) != required.end() ||
                           std::find(allowed.begin(), allowed.end(), flag) != allowed.end();
        if (!value || !known || !seen.insert(flag).second || !setFlag(args, flag, *value)) {
            return std::nullopt;
        }
    }
    for (const std::string& flag : required) {
        if (!seen.contains(flag)) {
            return std::nullopt;
        }
    }
    if (args.writers < 1 || args.writers > kMaxThreads || args.readers > kMaxThreads) {
        return std::nullopt;
    }
    return args;
}

std::string threadLogPath(const std::string& dir, std::uint64_t writer) {
    return dir + "/ops-" + std::to_string(writer) + ".log";
}

std::string writersPath(const std::string& dir) {
    return dir + "/writers";
}

// post: empty when dir may be used with writers threads, else the refusal.
//       With mayRecord, a dir with no logs and no writers file gets one.
std::string checkWriters(const std::string& dir, std::uint64_t writers, bool mayRecord) {
    bool anyLog = false;
    bool highLog = false;
    for (std::uint64_t t = 0; t < kMaxThreads; ++t) {
        if (std::filesystem::exists(threadLogPath(dir, t))) {
            anyLog = true;
            highLog = highLog || t >= writers;
        }
    }
    std::string recorded = "unknown";
    if (std::filesystem::exists(writersPath(dir))) {
        std::string problem;
        std::optional<std::string> read = readFile(writersPath(dir), problem);
        if (!read) {
            return "error: " + problem;
        }
        std::string text = std::move(*read);
        if (!text.empty() && text.back() == '\n') {
            text.pop_back();
        }
        recorded = text;
    } else if (mayRecord && !anyLog) {
        std::ofstream out(writersPath(dir));
        out << writers << "\n";
        if (!out.flush()) {
            return "error: cannot write " + writersPath(dir);
        }
        recorded = std::to_string(writers);
    }
    if (recorded != std::to_string(writers) || highLog) {
        return "error: " + dir + " was written with --writers " + recorded + ", got " +
               std::to_string(writers);
    }
    return {};
}

// The count of users whose C line writer 0 has written, published to the
// other threads; a friendship names only users below it.
class ConfirmedUsers {
public:
    explicit ConfirmedUsers(std::uint64_t start) : count_(start) {}

    std::uint64_t load() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return count_;
    }

    void publish(std::uint64_t count) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            count_ = count;
        }
        changed_.notify_all();
    }

    // post: no more users will be published, so waiters stop waiting
    void finish() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            finished_ = true;
        }
        changed_.notify_all();
    }

    // post: false when finish was called, else true once the count is above
    //       seen
    bool waitAbove(std::uint64_t seen) {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [&] { return finished_ || count_ > seen; });
        return count_ > seen;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::uint64_t count_;
    bool finished_ = false;
};

// The first store error of any thread; it stops every thread.
class RunError {
public:
    void set(const std::string& message) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!message_) {
            message_ = message;
        }
        stopped_.store(true);
    }
    bool stopped() const { return stopped_.load(); }
    std::optional<std::string> message() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return message_;
    }

private:
    mutable std::mutex mutex_;
    std::optional<std::string> message_;
    std::atomic<bool> stopped_{false};
};

// Picks the ops of writer owner of writers: writer 0 adds users 30, adds
// friendships 50 and removes friendships 20 in 100, like OpPicker; the other
// writers only add (80) and remove (20) their own pairs.
class ThreadPicker {
public:
    ThreadPicker(std::uint64_t seed, std::uint64_t owner, std::uint64_t writers, Network& network)
        : rng_(seed + owner), owner_(owner), writers_(writers), users_(network.numUsers()) {
        for (std::size_t id = 0; id < network.numUsers(); ++id) {
            for (std::size_t other : network.getUser(id)->getFriends()) {
                if (id < other && owns({id, other})) {
                    pairs_.emplace_back(id, other);
                    present_.emplace(id, other);
                }
            }
        }
    }

    // post: the next op on users below users, or nothing when this writer
    //       has no free pair this time
    std::optional<Op> next(std::uint64_t users) {
        const std::uint64_t roll = rng_() % 100;
        if (owner_ == 0 && (roll < 30 || users < 2)) {
            return userOp();
        }
        if (roll < 80 || pairs_.empty()) {
            return addOp(users);
        }
        const auto [a, b] = pairs_[rng_() % pairs_.size()];
        return Op{"F-", a, b, {}};
    }

    void confirmed(const Op& op) {
        if (op.kind == "U") {
            ++users_;
        } else if (op.kind == "F+") {
            pairs_.emplace_back(op.a, op.b);
            present_.emplace(op.a, op.b);
        } else {
            present_.erase({op.a, op.b});
            pairs_.erase(std::find(pairs_.begin(), pairs_.end(), Pair{op.a, op.b}));
        }
    }

private:
    bool owns(Pair pair) const { return (pair.first + pair.second) % writers_ == owner_; }

    Op userOp() {
        Op op{"U", users_, 0, {}};
        op.user.name = "user" + std::to_string(users_) + "-" + std::to_string(rng_() % 1000000);
        op.user.birthYear = 1940 + rng_() % 70;
        op.user.zip = 10000 + rng_() % 90000;
        return op;
    }

    std::optional<Op> addOp(std::uint64_t users) {
        if (users < 2) {
            return std::nullopt;
        }
        for (int tries = 0; tries < 20; ++tries) {
            std::uint64_t a = rng_() % users;
            std::uint64_t b = rng_() % users;
            if (a > b) {
                std::swap(a, b);
            }
            if (a != b && owns({a, b}) && !present_.contains({a, b})) {
                return Op{"F+", a, b, {}};
            }
        }
        return std::nullopt;
    }

    std::mt19937_64 rng_;
    std::uint64_t owner_;
    std::uint64_t writers_;
    std::uint64_t users_;
    std::vector<Pair> pairs_;
    std::set<Pair> present_;
};

struct Shared {
    DurableNetwork& db;
    ConfirmedUsers& users;
    RunError& error;
    std::atomic<std::uint64_t> confirmed{0};
    std::atomic<std::uint64_t> reads{0};
    std::atomic<std::uint64_t> verifyRuns{0};
    std::atomic<bool> writersDone{false};
};

// post: false after an error, which is recorded in shared.error
bool logAndRun(Shared& shared, OpsLog& log, const std::string& logPath, std::uint64_t seq,
               const Op& op) {
    if (!log.append(formatOp(seq, op))) {
        shared.error.set("cannot append to " + logPath);
        return false;
    }
    const Status status = runOp(shared.db, op);
    if (!status.ok()) {
        // Best effort, as in write: the error reaches stderr and the exit
        // code even when this line cannot be written.
        static_cast<void>(log.append("E " + std::to_string(seq) + " " + status.message() + "\n"));
        shared.error.set(status.message());
        return false;
    }
    if (!log.append("C " + std::to_string(seq) + "\n")) {
        shared.error.set("cannot append to " + logPath);
        return false;
    }
    return true;
}

void writerLoop(Shared& shared, ThreadPicker& picker, std::uint64_t owner, std::uint64_t seq,
                const ThreadArgs& args) {
    const std::string logPath = threadLogPath(args.dir, owner);
    OpsLog log(logPath);
    if (!log.ok()) {
        shared.error.set("cannot open " + logPath);
        return;
    }
    const std::uint64_t limit = args.maxOps.value_or(kMaxOpsPerRun);
    for (std::uint64_t done = 0; done < limit && !shared.error.stopped();) {
        const std::uint64_t users = shared.users.load();
        const std::optional<Op> op = picker.next(users);
        if (!op) {
            // No free pair yet: wait for writer 0 to confirm another user,
            // which costs no iteration; once writer 0 is done, an empty
            // iteration counts so the loop still ends.
            if (owner == 0 || !shared.users.waitAbove(users)) {
                ++done;
            }
            continue;
        }
        if (!logAndRun(shared, log, logPath, seq, *op)) {
            return;
        }
        picker.confirmed(*op);
        shared.confirmed.fetch_add(1);
        if (op->kind == "U") {
            shared.users.publish(op->a + 1);
        }
        ++seq;
        ++done;
    }
}

[[noreturn]] void readerMismatch(std::uint64_t reader, const std::string& what) {
    std::cout << "MISMATCH reader " << reader << " " << what << "\n" << std::flush;
    std::_Exit(kExitMismatch);
}

// One reader pass on user id: findUser must give that id, friendsOf strictly
// ascending ids below the user count read after it.
void readerPass(Shared& shared, std::uint64_t reader, std::uint64_t id, std::uint64_t pass) {
    const auto found = shared.db.findUser(id);
    if (!found.ok() || !found.value() || found.value()->id != id) {
        readerMismatch(reader, "findUser " + std::to_string(id) + " " + found.status().message());
    }
    const auto friends = shared.db.friendsOf(id);
    if (!friends.ok()) {
        readerMismatch(reader,
                       "friendsOf " + std::to_string(id) + " " + friends.status().message());
    }
    const std::uint64_t users = shared.db.numUsers();
    const std::vector<std::uint64_t>& ids = friends.value();
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] >= users || (i > 0 && ids[i - 1] >= ids[i])) {
            readerMismatch(reader, "friendsOf " + std::to_string(id) + " is not ascending below " +
                                       std::to_string(users));
        }
    }
    shared.reads.fetch_add(2);
    if (pass % kVerifyEvery == 0) {
        const Status index = shared.db.verifyIndex();
        if (!index.ok()) {
            readerMismatch(reader, "verifyIndex " + index.message());
        }
        shared.verifyRuns.fetch_add(1);
    }
}

void readerLoop(Shared& shared, std::uint64_t reader, std::uint64_t seed) {
    std::mt19937_64 rng(seed * 1000 + 500 + reader);
    std::uint64_t pass = 0;
    // A reader runs at least one pass once a user exists, so a short run
    // still proves the readers ran.
    while (!shared.error.stopped() && (!shared.writersDone.load() || pass == 0)) {
        const std::uint64_t users = shared.users.load();
        if (users == 0) {
            if (shared.writersDone.load()) {
                return;
            }
            std::this_thread::yield();
            continue;
        }
        ++pass;
        readerPass(shared, reader, rng() % users, pass);
    }
}

// post: the first sequence number of each writer's log, or nothing after
//       printing why a log cannot be built on, with exitCode set to the code
//       the process exits with
std::optional<std::vector<std::uint64_t>> firstSeqs(const ThreadArgs& args, int& exitCode) {
    std::vector<std::uint64_t> seqs;
    for (std::uint64_t t = 0; t < args.writers; ++t) {
        std::string problem;
        const std::string name = "ops-" + std::to_string(t) + ".log";
        const std::optional<std::string> text = readFile(threadLogPath(args.dir, t), problem);
        if (!text) {
            exitCode = fail(kExitStoreError, problem);
            return std::nullopt;
        }
        const std::optional<std::uint64_t> first = nextSeq(*text, problem, name);
        if (!first) {
            exitCode = fail(kExitUnresolved, problem);
            return std::nullopt;
        }
        seqs.push_back(*first);
    }
    return seqs;
}

int runThreads(const ThreadArgs& args, DurableNetwork& db, const std::vector<std::uint64_t>& seqs) {
    ConfirmedUsers users(db.numUsers());
    RunError error;
    Shared shared{db, users, error};
    std::vector<std::unique_ptr<ThreadPicker>> pickers;
    for (std::uint64_t t = 0; t < args.writers; ++t) {
        pickers.push_back(std::make_unique<ThreadPicker>(args.seed, t, args.writers, db.network()));
    }
    std::vector<std::thread> writers;
    for (std::uint64_t t = 0; t < args.writers; ++t) {
        writers.emplace_back([&, t] {
            writerLoop(shared, *pickers[t], t, seqs[t], args);
            if (t == 0) {
                users.finish();
            }
        });
    }
    std::vector<std::thread> readers;
    for (std::uint64_t r = 0; r < args.readers; ++r) {
        readers.emplace_back([&, r] { readerLoop(shared, r, args.seed); });
    }
    for (std::thread& writer : writers) {
        writer.join();
    }
    shared.writersDone.store(true);
    for (std::thread& reader : readers) {
        reader.join();
    }
    if (const std::optional<std::string> message = error.message()) {
        return fail(kExitStoreError, *message);
    }
    std::cout << "write-threads writers=" << args.writers << " readers=" << args.readers
              << " confirmed=" << shared.confirmed.load() << " reads=" << shared.reads.load()
              << " verify_index_runs=" << shared.verifyRuns.load() << "\n";
    return 0;
}

// ---------------------------------------------------------------------------
// verify-threads
// ---------------------------------------------------------------------------

struct Resolution {
    std::uint64_t writer = 0;
    std::uint64_t seq = 0;
    bool applied = false;
};

// post: applied or absent for the pending op of one log judged by its own
//       user or pair alone, or nothing when it is neither
std::optional<bool> resolveAlone(const Op& op, std::size_t known, const Actual& actual) {
    if (op.kind == "U") {
        if (op.a == known && actual.users.size() == known + 1 && actual.users[known] == op.user) {
            return true;
        }
        return actual.users.size() == known ? std::optional<bool>(false) : std::nullopt;
    }
    const bool forward = actual.friendships.contains({op.a, op.b});
    const bool backward = actual.friendships.contains({op.b, op.a});
    if (forward != backward) {
        return std::nullopt;
    }
    return op.kind == "F+" ? forward : !forward;
}

// post: the logs' confirmed ops merged into one model, users from log 0 only
Model mergeModels(const std::vector<Replay>& replays) {
    Model merged = replays.front().model;
    for (std::size_t t = 1; t < replays.size(); ++t) {
        merged.friendships.insert(replays[t].model.friendships.begin(),
                                  replays[t].model.friendships.end());
        merged.removedBy.insert(replays[t].model.removedBy.begin(),
                                replays[t].model.removedBy.end());
    }
    return merged;
}

// post: every log replayed after its torn line was cut, or nothing after
//       printing the first read, cut or replay error, with exitCode set to
//       the code the process exits with
std::optional<std::vector<Replay>> replayAll(const ThreadArgs& args, int& exitCode) {
    std::vector<Replay> replays;
    for (std::uint64_t t = 0; t < args.writers; ++t) {
        const std::string path = threadLogPath(args.dir, t);
        std::string problem;
        const std::optional<std::string> text =
            std::filesystem::exists(path) ? cutTornLine(path, problem) : std::string();
        if (!text) {
            exitCode = fail(kExitStoreError, problem);
            return std::nullopt;
        }
        Replay replay = replayLog(completeLines(*text));
        if (!replay.error.empty()) {
            std::cout << replay.error << " in ops-" << t << ".log\n";
            exitCode = kExitMismatch;
            return std::nullopt;
        }
        replays.push_back(std::move(replay));
    }
    return replays;
}

// post: the resolution of each log's pending attempt applied to model, or
//       nothing after printing the MISMATCH of an attempt that is neither
std::optional<std::vector<Resolution>> resolvePending(const std::vector<Replay>& replays,
                                                      const Actual& actual, Model& model) {
    std::vector<Resolution> resolutions;
    // Read before the loop applies anything: an applied add-user grows model.
    const std::size_t confirmedUsers = model.users.size();
    for (std::uint64_t t = 0; t < replays.size(); ++t) {
        if (!replays[t].pending) {
            continue;
        }
        const auto& [seq, op] = *replays[t].pending;
        const std::optional<bool> applied = resolveAlone(op, confirmedUsers, actual);
        if (!applied) {
            std::cout << "MISMATCH seq=" << seq << " in-flight attempt in ops-" << t
                      << ".log neither applied nor absent\n";
            return std::nullopt;
        }
        if (*applied) {
            model.apply(op, seq);
        }
        resolutions.push_back({t, seq, *applied});
    }
    return resolutions;
}

int printVerified(const ThreadArgs& args, const std::vector<Replay>& replays, const Model& model,
                  const std::vector<Resolution>& resolutions, DurableNetwork& db,
                  std::int64_t recoveryUs) {
    std::uint64_t confirmed = 0;
    for (const Replay& replay : replays) {
        confirmed += replay.confirmed;
    }
    const auto applied = static_cast<std::uint64_t>(std::count_if(
        resolutions.begin(), resolutions.end(), [](const Resolution& r) { return r.applied; }));
    const storage::RecoveryReport report = db.recovery();
    const Status closed = db.close();
    if (!closed.ok()) {
        return fail(kExitStoreError, closed.message());
    }
    std::cout << "verify-threads writers=" << args.writers << " confirmed=" << confirmed
              << " inflight=" << resolutions.size() << " applied=" << applied
              << " absent=" << resolutions.size() - applied << " users=" << model.users.size()
              << " friendships=" << model.undirectedFriendships()
              << " wal_records=" << report.recordsScanned
              << " images_applied=" << report.imagesApplied
              << " pages_repaired=" << report.pagesRepaired
              << " torn_bytes_cut=" << report.tornBytesCut << " recovery_us=" << recoveryUs
              << " index=ok index_rebuilt=" << report.indexRebuilt << "\n";
    return 0;
}

int verifyThreads(const ThreadArgs& args) {
    int exitCode = kExitMismatch;
    const std::optional<std::vector<Replay>> replays = replayAll(args, exitCode);
    if (!replays) {
        return exitCode;
    }
    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableNetwork::open(storePath(args.dir));
    const auto recoveryUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - started)
                                .count();
    if (!opened.ok()) {
        return fail(kExitStoreError, opened.status().message());
    }
    DurableNetwork& db = *opened.value();
    const Actual actual = actualOf(db.network());
    Model model = mergeModels(*replays);
    const std::optional<std::vector<Resolution>> resolutions =
        resolvePending(*replays, actual, model);
    if (!resolutions) {
        return kExitMismatch;
    }
    if (const std::string difference = firstDifference(model, actual); !difference.empty()) {
        std::cout << "MISMATCH " << difference << "\n";
        return kExitMismatch;
    }
    for (const Resolution& r : *resolutions) {
        OpsLog log(threadLogPath(args.dir, r.writer));
        const std::string line =
            "R " + std::to_string(r.seq) + (r.applied ? " applied\n" : " absent\n");
        if (!log.ok() || !log.append(line)) {
            return fail(kExitStoreError, "cannot append to " + threadLogPath(args.dir, r.writer));
        }
    }
    // The index must agree with the records the log recovered, key by key.
    if (const Status index = db.verifyIndex(); !index.ok()) {
        std::cout << "MISMATCH index " << index.message() << "\n";
        return kExitMismatch;
    }
    return printVerified(args, *replays, model, *resolutions, db, recoveryUs);
}

}  // namespace

int writeThreadsMain(int argc, char** argv) {
    const std::optional<ThreadArgs> args = parseThreadArgs(
        argc, argv, {"--seed", "--writers", "--readers"}, {"--checkpoint-records", "--max-ops"});
    if (!args) {
        return threadsUsage();
    }
    if (const std::string refused = checkWriters(args->dir, args->writers, true);
        !refused.empty()) {
        std::cerr << refused << "\n";
        return kExitUsage;
    }
    int exitCode = kExitUnresolved;
    const std::optional<std::vector<std::uint64_t>> seqs = firstSeqs(*args, exitCode);
    if (!seqs) {
        return exitCode;
    }
    DurableOptions options;
    options.checkpointRecords = args->checkpointRecords;
    auto opened = DurableNetwork::open(storePath(args->dir), options);
    if (!opened.ok()) {
        return fail(kExitStoreError, opened.status().message());
    }
    const int code = runThreads(*args, *opened.value(), *seqs);
    if (code != 0) {
        return code;
    }
    const Status closed = opened.value()->close();
    return closed.ok() ? 0 : fail(kExitStoreError, closed.message());
}

int verifyThreadsMain(int argc, char** argv) {
    const std::optional<ThreadArgs> args = parseThreadArgs(argc, argv, {"--writers"}, {});
    if (!args) {
        return threadsUsage();
    }
    if (const std::string refused = checkWriters(args->dir, args->writers, false);
        !refused.empty()) {
        std::cerr << refused << "\n";
        return kExitUsage;
    }
    return verifyThreads(*args);
}

}  // namespace graphstore::crashtool
