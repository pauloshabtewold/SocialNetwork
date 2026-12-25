// graphstore_crash: the real program behind the kill -9 proof.
//
//   graphstore_crash write <dir> --seed S [--checkpoint-records N]
//                    [--max-ops M] [--hold-after M]
//   graphstore_crash verify <dir>
//   graphstore_crash info
//
// write opens <dir>/store.gsdb through DurableNetwork and makes random
// changes. Before each call it appends "A <seq> <op>" to <dir>/ops.log, and
// only after the call returned Ok it appends "C <seq>", so a C line means
// exactly "the API confirmed this change". Each line is one write(2) on an
// O_APPEND descriptor: a completed write stays in the OS cache when the
// process is killed, so ops.log survives kill -9 like the store does.
//
// verify replays the C lines into a model, resolves the one attempt a kill may
// have left in flight by comparing exact state, appends "R <seq> applied" or
// "R <seq> absent", then checks the B+ tree index of store.gsdb.idx against
// the recovered records with verifyIndex, and exits 1 on the first
// difference.
//
// Exit codes: 0 done, 1 mismatch, 2 usage, 3 an unresolved attempt or torn
// line in ops.log, 4 a store error.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "db/durable_network.h"
#include "storage/durable_store.h"
#include "storage/status.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::storage::DurableOptions;
using graphstore::storage::Status;

constexpr int kExitMismatch = 1;
constexpr int kExitUsage = 2;
constexpr int kExitUnresolved = 3;
constexpr int kExitStoreError = 4;

// Bounds that only stop a writer nobody kills; the drivers kill it long before.
constexpr std::uint64_t kMaxOpsPerRun = 1000000;
// Equal to the held-file poll timeout of recovery_time.sh.
constexpr int kHoldSeconds = 600;

struct UserFields {
    std::string name;
    std::uint64_t birthYear = 0;
    std::uint64_t zip = 0;

    bool operator==(const UserFields&) const = default;
};

// One logged change. kind is U (add user), F+ (add friendship) or F-
// (remove friendship).
struct Op {
    std::string kind;
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    UserFields user;
};

// The state a store must hold: users by id and directed friendships, with the
// sequence number of the op that last changed each, to name it on a mismatch.
struct Model {
    std::vector<UserFields> users;
    std::vector<std::uint64_t> userSeq;
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> friendships;
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> removedBy;

    void apply(const Op& op, std::uint64_t seq) {
        if (op.kind == "U") {
            users.push_back(op.user);
            userSeq.push_back(seq);
            return;
        }
        for (const auto& key : {std::pair{op.a, op.b}, std::pair{op.b, op.a}}) {
            if (op.kind == "F+") {
                friendships[key] = seq;
                removedBy.erase(key);
            } else {
                friendships.erase(key);
                removedBy[key] = seq;
            }
        }
    }

    std::uint64_t undirectedFriendships() const {
        std::uint64_t count = 0;
        for (const auto& [key, seq] : friendships) {
            count += key.first < key.second ? 1 : 0;
        }
        return count;
    }
};

std::string opsLogPath(const std::string& dir) {
    return dir + "/ops.log";
}

std::string storePath(const std::string& dir) {
    return dir + "/store.gsdb";
}

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::vector<std::string> completeLines(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    for (std::size_t end = text.find('\n'); end != std::string::npos;
         end = text.find('\n', start)) {
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

// post: the op of an "A <seq> <op>" line, or nothing when it does not parse
std::optional<Op> parseOp(std::istringstream& in) {
    Op op;
    in >> op.kind;
    if (op.kind == "U") {
        std::uint64_t id = 0;
        in >> id >> op.user.birthYear >> op.user.zip;
        in.get();
        std::getline(in, op.user.name);
        op.a = id;
    } else if (op.kind == "F+" || op.kind == "F-") {
        in >> op.a >> op.b;
    } else {
        return std::nullopt;
    }
    if (in.fail()) {
        return std::nullopt;
    }
    return op;
}

std::string formatOp(std::uint64_t seq, const Op& op) {
    std::string line = "A " + std::to_string(seq) + " " + op.kind + " ";
    if (op.kind == "U") {
        line += std::to_string(op.a) + " " + std::to_string(op.user.birthYear) + " " +
                std::to_string(op.user.zip) + " " + op.user.name;
    } else {
        line += std::to_string(op.a) + " " + std::to_string(op.b);
    }
    return line + "\n";
}

// Appends whole lines to ops.log, one write(2) per line.
class OpsLog {
public:
    explicit OpsLog(const std::string& path)
        : fd_(::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644)) {}
    OpsLog(const OpsLog&) = delete;
    OpsLog& operator=(const OpsLog&) = delete;
    ~OpsLog() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

    bool ok() const { return fd_ >= 0; }

    bool append(const std::string& line) {
        return ::write(fd_, line.data(), line.size()) == static_cast<ssize_t>(line.size());
    }

private:
    int fd_;
};

int fail(int code, const std::string& message) {
    std::cerr << "graphstore_crash: " << message << "\n";
    return code;
}

// ---------------------------------------------------------------------------
// write
// ---------------------------------------------------------------------------

struct WriteArgs {
    std::string dir;
    std::uint64_t seed = 0;
    std::uint64_t checkpointRecords = DurableOptions{}.checkpointRecords;
    std::optional<std::uint64_t> maxOps;
    std::optional<std::uint64_t> holdAfter;
};

std::optional<WriteArgs> parseWriteArgs(int argc, char** argv) {
    if (argc < 3) {
        return std::nullopt;
    }
    WriteArgs args;
    args.dir = argv[2];
    bool seeded = false;
    for (int i = 3; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::uint64_t value = std::strtoull(argv[i + 1], nullptr, 10);
        if (flag == "--seed") {
            args.seed = value;
            seeded = true;
        } else if (flag == "--checkpoint-records") {
            args.checkpointRecords = value;
        } else if (flag == "--max-ops") {
            args.maxOps = value;
        } else if (flag == "--hold-after") {
            args.holdAfter = value;
        } else {
            return std::nullopt;
        }
    }
    if (!seeded || argc % 2 == 0) {
        return std::nullopt;
    }
    return args;
}

// post: the next sequence number, or an error naming the unresolved attempt
//       or torn line that the writer must not build on
std::optional<std::uint64_t> nextSeq(const std::string& text, std::string& problem) {
    if (!text.empty() && text.back() != '\n') {
        problem = "ops.log ends inside a line; run verify first";
        return std::nullopt;
    }
    const std::vector<std::string> lines = completeLines(text);
    if (lines.empty()) {
        return 1;
    }
    std::istringstream last(lines.back());
    std::string tag;
    std::uint64_t seq = 0;
    last >> tag >> seq;
    // An E line leaves its attempt pending just as a bare A line does.
    if (tag == "A" || tag == "E") {
        problem = "unresolved attempt " + std::to_string(seq) + "; run verify first";
        return std::nullopt;
    }
    return seq + 1;
}

// Picks random changes: addUser while fewer than 2 users, else addUser 30,
// addFriendship 50 and removeFriendship 20 in 100.
class OpPicker {
public:
    OpPicker(std::uint64_t seed, Network& network) : rng_(seed) {
        for (std::size_t id = 0; id < network.numUsers(); ++id) {
            for (std::size_t other : network.getUser(id)->getFriends()) {
                if (id < other) {
                    pairs_.emplace_back(id, other);
                    present_.emplace(id, other);
                }
            }
        }
        users_ = network.numUsers();
    }

    Op next() {
        const std::uint64_t roll = rng_() % 100;
        if (users_ >= 2 && roll >= 30 && roll < 80) {
            for (int tries = 0; tries < 20; ++tries) {
                std::uint64_t a = rng_() % users_;
                std::uint64_t b = rng_() % users_;
                if (a > b) {
                    std::swap(a, b);
                }
                if (a != b && !present_.contains({a, b})) {
                    return {"F+", a, b, {}};
                }
            }
        }
        if (users_ >= 2 && roll >= 80 && !pairs_.empty()) {
            const auto [a, b] = pairs_[rng_() % pairs_.size()];
            return {"F-", a, b, {}};
        }
        Op op{"U", users_, 0, {}};
        op.user.name = "user" + std::to_string(users_) + "-" + std::to_string(rng_() % 1000000);
        op.user.birthYear = 1940 + rng_() % 70;
        op.user.zip = 10000 + rng_() % 90000;
        return op;
    }

    // post: the picker's view follows a confirmed op
    void confirmed(const Op& op) {
        if (op.kind == "U") {
            ++users_;
        } else if (op.kind == "F+") {
            pairs_.emplace_back(op.a, op.b);
            present_.emplace(op.a, op.b);
        } else {
            present_.erase({op.a, op.b});
            for (auto& pair : pairs_) {
                if (pair == std::pair{op.a, op.b}) {
                    pair = pairs_.back();
                    pairs_.pop_back();
                    break;
                }
            }
        }
    }

private:
    std::mt19937_64 rng_;
    std::uint64_t users_ = 0;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs_;
    std::set<std::pair<std::uint64_t, std::uint64_t>> present_;
};

Status runOp(DurableNetwork& db, const Op& op) {
    if (op.kind == "U") {
        return db.addUser(op.user.name, op.user.birthYear, op.user.zip).status();
    }
    if (op.kind == "F+") {
        return db.addFriendship(op.a, op.b);
    }
    return db.removeFriendship(op.a, op.b);
}

// Writes <dir>/held and sleeps until the driver kills the process.
int hold(const std::string& dir) {
    std::ofstream(dir + "/held") << "held\n";
    std::this_thread::sleep_for(std::chrono::seconds(kHoldSeconds));
    return fail(kExitStoreError, "held for " + std::to_string(kHoldSeconds) +
                                     " seconds and nobody killed the writer");
}

int writeMode(const WriteArgs& args) {
    std::string problem;
    const std::optional<std::uint64_t> first = nextSeq(readFile(opsLogPath(args.dir)), problem);
    if (!first) {
        return fail(kExitUnresolved, problem);
    }
    DurableOptions options;
    options.checkpointRecords = args.checkpointRecords;
    auto opened = DurableNetwork::open(storePath(args.dir), options);
    if (!opened.ok()) {
        return fail(kExitStoreError, opened.status().message());
    }
    DurableNetwork& db = *opened.value();
    OpsLog log(opsLogPath(args.dir));
    if (!log.ok()) {
        return fail(kExitStoreError, "cannot open " + opsLogPath(args.dir));
    }
    OpPicker picker(args.seed, db.network());
    std::uint64_t seq = *first;
    for (std::uint64_t done = 0; done < kMaxOpsPerRun; ++done, ++seq) {
        if (args.holdAfter && done == *args.holdAfter) {
            return hold(args.dir);
        }
        if (args.maxOps && done == *args.maxOps) {
            break;
        }
        const Op op = picker.next();
        if (!log.append(formatOp(seq, op))) {
            return fail(kExitStoreError, "cannot append to " + opsLogPath(args.dir));
        }
        const Status status = runOp(db, op);
        if (!status.ok()) {
            // Best effort: the store error is reported on stderr and in the
            // exit code even when this line cannot be written.
            static_cast<void>(log.append("E " + std::to_string(seq) + " " + status.message() + "\n"));
            return fail(kExitStoreError, status.message());
        }
        if (!log.append("C " + std::to_string(seq) + "\n")) {
            return fail(kExitStoreError, "cannot append to " + opsLogPath(args.dir));
        }
        picker.confirmed(op);
    }
    const Status closed = db.close();
    return closed.ok() ? 0 : fail(kExitStoreError, closed.message());
}

// ---------------------------------------------------------------------------
// verify
// ---------------------------------------------------------------------------

// The state a DurableNetwork holds, in the shape of Model.
struct Actual {
    std::vector<UserFields> users;
    std::set<std::pair<std::uint64_t, std::uint64_t>> friendships;
};

Actual actualOf(Network& network) {
    Actual actual;
    for (std::size_t id = 0; id < network.numUsers(); ++id) {
        const User& user = *network.getUser(id);
        actual.users.push_back({user.getName(), user.getYear(), user.getZip()});
        for (std::size_t other : user.getFriends()) {
            actual.friendships.emplace(id, other);
        }
    }
    return actual;
}

// post: "" when actual equals model, else the first difference as
//       "seq=<n> <what>"
std::string firstDifference(const Model& model, const Actual& actual) {
    for (std::size_t id = 0; id < model.users.size(); ++id) {
        const std::string seq = "seq=" + std::to_string(model.userSeq[id]);
        if (id >= actual.users.size()) {
            return seq + " confirmed user " + std::to_string(id) + " is missing";
        }
        if (!(actual.users[id] == model.users[id])) {
            return seq + " user " + std::to_string(id) + " holds other fields";
        }
    }
    if (actual.users.size() > model.users.size()) {
        return "seq=none user " + std::to_string(model.users.size()) +
               " exists but was never confirmed";
    }
    for (const auto& [key, seq] : model.friendships) {
        if (!actual.friendships.contains(key)) {
            return "seq=" + std::to_string(seq) + " confirmed friendship " +
                   std::to_string(key.first) + "-" + std::to_string(key.second) + " is missing";
        }
    }
    for (const auto& key : actual.friendships) {
        if (!model.friendships.contains(key)) {
            const auto removed = model.removedBy.find(key);
            const std::string seq =
                removed == model.removedBy.end() ? "none" : std::to_string(removed->second);
            return "seq=" + seq + " friendship " + std::to_string(key.first) + "-" +
                   std::to_string(key.second) + " exists but is not confirmed";
        }
    }
    return {};
}

// The ops.log replay: confirmed ops in the model and at most one pending one.
struct Replay {
    Model model;
    std::uint64_t confirmed = 0;
    std::optional<std::pair<std::uint64_t, Op>> pending;
    std::string error;
};

Replay replayLog(const std::vector<std::string>& lines) {
    Replay replay;
    for (const std::string& line : lines) {
        std::istringstream in(line);
        std::string tag;
        std::uint64_t seq = 0;
        in >> tag >> seq;
        if (tag == "A") {
            if (replay.pending) {
                replay.error = "MISMATCH seq=" + std::to_string(seq) +
                               " more than one unresolved attempt";
                return replay;
            }
            const std::optional<Op> op = parseOp(in);
            if (!op) {
                replay.error = "MISMATCH seq=" + std::to_string(seq) + " unreadable attempt";
                return replay;
            }
            replay.pending.emplace(seq, *op);
            continue;
        }
        if (tag == "E") {
            // The call failed after the attempt was logged; the store may or
            // may not hold it, so it stays pending for the exact comparison.
            continue;
        }
        if (!replay.pending || replay.pending->first != seq) {
            replay.error = "MISMATCH seq=" + std::to_string(seq) + " " + tag +
                           " line without its attempt";
            return replay;
        }
        std::string outcome;
        in >> outcome;
        if (tag == "C" || (tag == "R" && outcome == "applied")) {
            replay.model.apply(replay.pending->second, seq);
            replay.confirmed += tag == "C" ? 1 : 0;
        }
        replay.pending.reset();
    }
    return replay;
}

// post: the text of ops.log with a final line that has no newline cut off,
//       which a kill during that line's write can leave
std::string cutTornLine(const std::string& path) {
    std::string text = readFile(path);
    const std::size_t end = text.rfind('\n');
    const std::size_t keep = end == std::string::npos ? 0 : end + 1;
    if (keep != text.size()) {
        text.resize(keep);
        std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    }
    return text;
}

int verifyMode(const std::string& dir) {
    const std::string text = cutTornLine(opsLogPath(dir));
    Replay replay = replayLog(completeLines(text));
    if (!replay.error.empty()) {
        std::cout << replay.error << "\n";
        return kExitMismatch;
    }
    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableNetwork::open(storePath(dir));
    const auto recoveryUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - started)
                                .count();
    if (!opened.ok()) {
        return fail(kExitStoreError, opened.status().message());
    }
    DurableNetwork& db = *opened.value();
    const Actual actual = actualOf(db.network());

    std::string inflight = "none";
    std::string resolved = "none";
    if (replay.pending) {
        const auto [seq, op] = *replay.pending;
        inflight = std::to_string(seq);
        Model applied = replay.model;
        applied.apply(op, seq);
        if (firstDifference(replay.model, actual).empty()) {
            resolved = "absent";
        } else if (firstDifference(applied, actual).empty()) {
            resolved = "applied";
            replay.model = std::move(applied);
        } else {
            std::cout << "MISMATCH " << firstDifference(replay.model, actual)
                      << " (in-flight attempt " << seq << " neither applied nor absent)\n";
            return kExitMismatch;
        }
        OpsLog log(opsLogPath(dir));
        if (!log.ok() || !log.append("R " + std::to_string(seq) + " " + resolved + "\n")) {
            return fail(kExitStoreError, "cannot append to " + opsLogPath(dir));
        }
    } else if (const std::string difference = firstDifference(replay.model, actual);
               !difference.empty()) {
        std::cout << "MISMATCH " << difference << "\n";
        return kExitMismatch;
    }

    // The index must agree with the records the log recovered, key by key.
    if (const Status index = db.verifyIndex(); !index.ok()) {
        std::cout << "MISMATCH index " << index.message() << "\n";
        return kExitMismatch;
    }

    const auto& report = db.recovery();
    const Status closed = db.close();
    if (!closed.ok()) {
        return fail(kExitStoreError, closed.message());
    }
    std::cout << "verify confirmed=" << replay.confirmed << " inflight=" << inflight
              << " resolved=" << resolved << " users=" << replay.model.users.size()
              << " friendships=" << replay.model.undirectedFriendships()
              << " wal_records=" << report.recordsScanned
              << " images_applied=" << report.imagesApplied
              << " pages_repaired=" << report.pagesRepaired
              << " torn_bytes_cut=" << report.tornBytesCut << " recovery_us=" << recoveryUs
              << " index=ok index_rebuilt=" << report.indexRebuilt << "\n";
    return 0;
}

// ---------------------------------------------------------------------------
// info
// ---------------------------------------------------------------------------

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

int usage() {
    return fail(kExitUsage,
                "usage: graphstore_crash write <dir> --seed S [--checkpoint-records N] "
                "[--max-ops M] [--hold-after M] | verify <dir> | info");
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "info" && argc == 2) {
        return infoMode();
    }
    if (mode == "verify" && argc == 3) {
        return verifyMode(argv[2]);
    }
    if (mode == "write") {
        const std::optional<WriteArgs> args = parseWriteArgs(argc, argv);
        return args ? writeMode(*args) : usage();
    }
    return usage();
}
