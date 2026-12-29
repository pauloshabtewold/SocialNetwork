#ifndef GRAPHSTORE_TOOLS_CRASH_CRASH_MODEL_H
#define GRAPHSTORE_TOOLS_CRASH_CRASH_MODEL_H

// The model shared by every graphstore_crash mode: logged ops, the state a
// store must hold, the ops log replay and the comparison with a real store.
// write and verify (crash_harness.cpp) and write-threads and verify-threads
// (crash_threads.cpp) use this one copy, so the single-writer and threaded
// checks stay in step.

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

#include "db/durable_network.h"
#include "graph/network.h"
#include "storage/status.h"

namespace graphstore::crashtool {

using storage::Status;

inline constexpr int kExitMismatch = 1;
inline constexpr int kExitUsage = 2;
inline constexpr int kExitUnresolved = 3;
inline constexpr int kExitStoreError = 4;

// Bounds that only stop a writer nobody kills; the drivers kill it long before.
inline constexpr std::uint64_t kMaxOpsPerRun = 1000000;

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

// The state a DurableNetwork holds, in the shape of Model.
struct Actual {
    std::vector<UserFields> users;
    std::set<std::pair<std::uint64_t, std::uint64_t>> friendships;
};

// An ops log replay: confirmed ops in the model and at most one pending one.
struct Replay {
    Model model;
    std::uint64_t confirmed = 0;
    std::optional<std::pair<std::uint64_t, Op>> pending;
    std::string error;
};

// Appends whole lines to an ops log, one write(2) per line.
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

std::string opsLogPath(const std::string& dir);
std::string storePath(const std::string& dir);
// post: the whole number text holds, or nothing unless text is 1 to 19
//       decimal digits
std::optional<std::uint64_t> parseCount(const std::string& text);
// post: the bytes of the file at path, "" when it does not exist (ENOENT), or
//       nothing with problem naming path and the reason for any other open or
//       read error
std::optional<std::string> readFile(const std::string& path, std::string& problem);
std::vector<std::string> completeLines(const std::string& text);
// post: the op of an "A <seq> <op>" line, or nothing when it does not parse
std::optional<Op> parseOp(std::istringstream& in);
std::string formatOp(std::uint64_t seq, const Op& op);

// post: prints "graphstore_crash: <message>" on stderr and returns code
int fail(int code, const std::string& message);

// post: the next sequence number, or an error naming the unresolved attempt
//       or torn line that the writer must not build on; name is the log's
//       file name in the error
std::optional<std::uint64_t> nextSeq(const std::string& text, std::string& problem,
                                     const std::string& name = "ops.log");

Status runOp(DurableNetwork& db, const Op& op);

Actual actualOf(Network& network);
// post: "" when actual equals model, else the first difference as
//       "seq=<n> <what>"
std::string firstDifference(const Model& model, const Actual& actual);
Replay replayLog(const std::vector<std::string>& lines);
// post: the text of the log at path with a final line that has no newline cut
//       off, which a kill during that line's write can leave; nothing with
//       problem set when the log cannot be read or the cut cannot be made
std::optional<std::string> cutTornLine(const std::string& path, std::string& problem);

// The threaded modes in crash_threads.cpp; argv[1] is the mode name.
int writeThreadsMain(int argc, char** argv);
int verifyThreadsMain(int argc, char** argv);

}  // namespace graphstore::crashtool

#endif
