#include "crash_model.h"

#include <algorithm>
#include <cerrno>
#include <iostream>
#include <system_error>

// Definitions for crash_model.h; behavior is the milestone 4 harness's.

namespace graphstore::crashtool {

std::string opsLogPath(const std::string& dir) {
    return dir + "/ops.log";
}

std::string storePath(const std::string& dir) {
    return dir + "/store.gsdb";
}

namespace {

// std::strerror may return a static buffer shared between threads;
// std::generic_category builds the same text on strerror_r.
std::string errnoMessage(int err) {
    return std::generic_category().message(err);
}

}  // namespace

std::optional<std::uint64_t> parseCount(const std::string& text) {
    if (text.empty() || text.size() > 19 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return std::nullopt;
    }
    return std::stoull(text);
}

std::optional<std::string> readFile(const std::string& path, std::string& problem) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        const int err = errno;
        if (err == ENOENT) {
            return std::string();
        }
        problem = "cannot read " + path + ": " + errnoMessage(err);
        return std::nullopt;
    }
    std::string text;
    char buffer[65536];
    while (true) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n < 0) {
            const int err = errno;
            if (err == EINTR) {
                continue;
            }
            ::close(fd);
            problem = "cannot read " + path + ": " + errnoMessage(err);
            return std::nullopt;
        }
        if (n == 0) {
            break;
        }
        text.append(buffer, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return text;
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

int fail(int code, const std::string& message) {
    std::cerr << "graphstore_crash: " << message << "\n";
    return code;
}

std::optional<std::uint64_t> nextSeq(const std::string& text, std::string& problem,
                                     const std::string& name) {
    if (!text.empty() && text.back() != '\n') {
        problem = name + " ends inside a line; run verify first";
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

Status runOp(DurableNetwork& db, const Op& op) {
    if (op.kind == "U") {
        return db.addUser(op.user.name, op.user.birthYear, op.user.zip).status();
    }
    if (op.kind == "F+") {
        return db.addFriendship(op.a, op.b);
    }
    return db.removeFriendship(op.a, op.b);
}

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

std::optional<std::string> cutTornLine(const std::string& path, std::string& problem) {
    std::optional<std::string> text = readFile(path, problem);
    if (!text) {
        return std::nullopt;
    }
    const std::size_t end = text->rfind('\n');
    const std::size_t keep = end == std::string::npos ? 0 : end + 1;
    if (keep != text->size()) {
        if (::truncate(path.c_str(), static_cast<off_t>(keep)) != 0) {
            const int err = errno;
            problem = "cannot cut the torn line of " + path + ": " + errnoMessage(err);
            return std::nullopt;
        }
        text->resize(keep);
    }
    return text;
}

}  // namespace graphstore::crashtool
