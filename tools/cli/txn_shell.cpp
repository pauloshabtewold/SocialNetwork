// The shell side of txn_shell.h: begin, commit and rollback, and the queueing
// of change commands while a transaction is open.

#include "txn_shell.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "bench_data.h"
#include "storage/status.h"

namespace graphstore::cli {

namespace {

// post: the id word names when it is a committed or a queued user; nothing
//       after printing the usage line of command or 'unknown user <id>', as
//       the direct command does
std::optional<std::size_t> pendingUser(const Transaction& txn, const std::string& command,
                                       const std::string& word, std::ostream& err) {
    const std::optional<std::uint64_t> value = benchdata::parseWhole(word);
    if (!value) {
        err << usageLine(command);
        return std::nullopt;
    }
    if (*value >= txn.userCount()) {
        err << "unknown user " << *value << "\n";
        return std::nullopt;
    }
    return static_cast<std::size_t>(*value);
}

int queueChange(Transaction& txn, const std::vector<std::string>& words, std::ostream& out,
                std::ostream& err) {
    const std::string& command = words[0];
    const std::vector<std::string> args(words.begin() + 1, words.end());
    if (command == "add-user") {
        const std::optional<NewUser> user = parseAddUserArgs(args);
        if (!user) {
            err << usageLine(command);
            return kExitUsage;
        }
        storage::Result<std::size_t> queued = txn.addUser(user->name, user->birthYear, user->zip);
        if (!queued.ok()) {
            err << queued.status().message() << "\n";
            return kExitStore;
        }
        out << "queued add-user id=" << queued.value() << "\n";
        return kExitOk;
    }
    if (args.size() != 2) {
        err << usageLine(command);
        return kExitUsage;
    }
    const std::optional<std::size_t> a = pendingUser(txn, command, args[0], err);
    if (!a) {
        return kExitUsage;
    }
    const std::optional<std::size_t> b = pendingUser(txn, command, args[1], err);
    if (!b) {
        return kExitUsage;
    }
    const bool add = command == "add-friend";
    const storage::Status queued = add ? txn.addFriendship(*a, *b) : txn.removeFriendship(*a, *b);
    if (!queued.ok()) {
        err << queued.message() << "\n";
        return kExitStore;
    }
    out << "queued " << command << " a=" << *a << " b=" << *b << "\n";
    return kExitOk;
}

// post: begin, commit or rollback (words[0]) run on state; its exit code
int runTxnControl(TxnState& state, Session& session, const std::vector<std::string>& words,
                  std::ostream& out, std::ostream& err) {
    const std::string& command = words[0];
    const bool open = state.txn.has_value();
    if (words.size() != 1) {
        err << "usage: " << command << "\n";
        return kExitUsage;
    }
    if (command == "begin") {
        if (open) {
            err << "begin: a transaction is already open\n";
            return kExitUsage;
        }
        state.txn.emplace(session.net.begin());
        out << "transaction begun\n";
        return kExitOk;
    }
    if (!open) {
        err << command << ": no open transaction\n";
        return kExitUsage;
    }
    Transaction txn = std::move(*state.txn);
    state.txn.reset();
    if (command == "rollback") {
        const std::size_t dropped = txn.changeCount();
        const storage::Status rolled = txn.rollback();
        if (!rolled.ok()) {
            err << rolled.message() << "\n";
            return kExitStore;
        }
        out << "rolled back changes=" << dropped << "\n";
        return kExitOk;
    }
    storage::Result<std::size_t> done = txn.commit();
    if (!done.ok()) {
        err << done.status().message() << "\n";
        return kExitStore;
    }
    out << "committed changes=" << done.value() << "\n";
    return kExitOk;
}

}  // namespace

int runTxnLine(TxnState& state, Session& session, const std::vector<std::string>& words,
               std::ostream& out, std::ostream& err, bool& handled) {
    handled = false;
    if (words.empty()) {
        return kExitOk;
    }
    const std::string& command = words[0];
    const bool open = state.txn.has_value();
    if (command == "begin" || command == "commit" || command == "rollback") {
        handled = true;
        return runTxnControl(state, session, words, out, err);
    }
    if (open && (command == "add-user" || command == "add-friend" || command == "remove-friend")) {
        handled = true;
        return queueChange(*state.txn, words, out, err);
    }
    return kExitOk;
}

}  // namespace graphstore::cli
