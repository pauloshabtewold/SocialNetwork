// graphstore_crash: the real program behind the kill -9 proof.
//
//   graphstore_crash write <dir> --seed S [--checkpoint-records N]
//                    [--max-ops M] [--hold-after M]
//   graphstore_crash verify <dir>
//   graphstore_crash write-threads <dir> --seed S --writers W --readers R
//                    [--checkpoint-records N] [--max-ops M]
//   graphstore_crash verify-threads <dir> --writers W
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
// write-threads and verify-threads, the same proof with several writer
// threads and reader threads on one store, are in crash_threads.cpp; the
// model all four modes share is in crash_model.h.
//
// Exit codes: 0 done, 1 mismatch, 2 usage, 3 an unresolved attempt or torn
// line in ops.log, 4 a store error.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "crash_model.h"
#include "db/durable_network.h"
#include "storage/durable_store.h"
#include "storage/status.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::storage::DurableOptions;
using graphstore::storage::Status;
using graphstore::crashtool::Actual;
using graphstore::crashtool::actualOf;
using graphstore::crashtool::completeLines;
using graphstore::crashtool::cutTornLine;
using graphstore::crashtool::fail;
using graphstore::crashtool::firstDifference;
using graphstore::crashtool::formatOp;
using graphstore::crashtool::kExitMismatch;
using graphstore::crashtool::kExitStoreError;
using graphstore::crashtool::kExitUnresolved;
using graphstore::crashtool::kExitUsage;
using graphstore::crashtool::kMaxOpsPerRun;
using graphstore::crashtool::Model;
using graphstore::crashtool::nextSeq;
using graphstore::crashtool::Op;
using graphstore::crashtool::OpsLog;
using graphstore::crashtool::opsLogPath;
using graphstore::crashtool::parseCount;
using graphstore::crashtool::readFile;
using graphstore::crashtool::Replay;
using graphstore::crashtool::replayLog;
using graphstore::crashtool::runOp;
using graphstore::crashtool::storePath;
using graphstore::crashtool::verifyThreadsMain;
using graphstore::crashtool::writeThreadsMain;

// Equal to the held-file poll timeout of recovery_time.sh.
constexpr int kHoldSeconds = 600;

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
        const std::optional<std::uint64_t> parsed = parseCount(argv[i + 1]);
        if (!parsed) {
            return std::nullopt;
        }
        const std::uint64_t value = *parsed;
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

// Writes <dir>/held and sleeps until the driver kills the process.
int hold(const std::string& dir) {
    std::ofstream held(dir + "/held");
    held << "held\n";
    if (!held.flush()) {
        return fail(kExitStoreError, "cannot write " + dir + "/held");
    }
    std::this_thread::sleep_for(std::chrono::seconds(kHoldSeconds));
    return fail(kExitStoreError, "held for " + std::to_string(kHoldSeconds) +
                                     " seconds and nobody killed the writer");
}

int writeMode(const WriteArgs& args) {
    std::string problem;
    const std::optional<std::string> text = readFile(opsLogPath(args.dir), problem);
    if (!text) {
        return fail(kExitStoreError, problem);
    }
    const std::optional<std::uint64_t> first = nextSeq(*text, problem);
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

int verifyMode(const std::string& dir) {
    std::string problem;
    const std::optional<std::string> text = cutTornLine(opsLogPath(dir), problem);
    if (!text) {
        return fail(kExitStoreError, problem);
    }
    Replay replay = replayLog(completeLines(*text));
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
                "[--max-ops M] [--hold-after M] | verify <dir> | write-threads <dir> --seed S "
                "--writers W --readers R [--checkpoint-records N] [--max-ops M] | "
                "verify-threads <dir> --writers W | info");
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
    if (mode == "write-threads") {
        return writeThreadsMain(argc, argv);
    }
    if (mode == "verify-threads") {
        return verifyThreadsMain(argc, argv);
    }
    return usage();
}
