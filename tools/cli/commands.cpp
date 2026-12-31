// Each result line is key=value fields with fixed keys per command; a user's
// name, which may hold spaces, is always the last field, so scripts split the
// line on spaces up to the name. A file= value is printed as given, so a
// users file path must not hold spaces for the line to split this way.

#include "commands.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "bench_data.h"
#include "seed_network.h"
#include "txn_shell.h"
#include "graph/network.h"
#include "graph/user.h"
#include "storage/page.h"
#include "storage/recovery.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace graphstore::cli {

namespace {

using benchdata::friendRecords;
using storage::LookupPath;
using storage::Status;

struct Command;

// One command call: the words after the command name, the streams and the
// command, so a handler can print its own usage line.
struct Call {
    Session& session;
    const std::vector<std::string>& args;
    std::ostream& out;
    std::ostream& err;
    const Command& command;

    int usage() const;
    int storeError(const Status& status) const {
        err << status.message() << "\n";
        return kExitStore;
    }
};

using Handler = int (*)(const Call&);

struct Command {
    const char* name;
    const char* args;
    Handler run;
};

// post: the command's usage line on err; kExitUsage
int Call::usage() const {
    err << "usage: " << command.name << (command.args[0] != '\0' ? " " : "") << command.args
        << "\n";
    return kExitUsage;
}

// post: ids joined by commas, or 'none' when empty
template <typename Id>
std::string joinIds(const std::vector<Id>& ids) {
    if (ids.empty()) {
        return "none";
    }
    std::string text;
    for (const Id id : ids) {
        if (!text.empty()) {
            text += ",";
        }
        text += std::to_string(id);
    }
    return text;
}

std::uint64_t nanosSince(std::chrono::steady_clock::time_point started) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now() - started)
                                          .count());
}

// post: whether the optional flag follows the required arguments; nothing for
//       any other word or argument count, which the caller reports as usage
std::optional<bool> optionalFlag(const std::vector<std::string>& args, std::size_t required,
                                 const char* flag) {
    if (args.size() == required) {
        return false;
    }
    if (args.size() == required + 1 && args[required] == flag) {
        return true;
    }
    return std::nullopt;
}

// Network::shortestPath and the other queries answer an out-of-range id with
// an empty result, which would print 'none' for a typo as if the graph had no
// answer, so every id is checked against numUsers first.
// post: the id word names when it is a user; nothing after printing a usage
//       line or 'unknown user <id>'
std::optional<std::size_t> userArg(const Call& call, const std::string& word) {
    const std::optional<std::uint64_t> value = benchdata::parseWhole(word);
    if (!value) {
        call.usage();
        return std::nullopt;
    }
    if (*value >= call.session.net.numUsers()) {
        call.err << "unknown user " << *value << "\n";
        return std::nullopt;
    }
    return static_cast<std::size_t>(*value);
}

// readUsers does not require both users of a friendship to list each other,
// so a pair is counted once whether one or both directions are listed.
std::uint64_t friendshipPairs(Network& network) {
    std::uint64_t pairs = 0;
    for (std::size_t a = 0; a < network.numUsers(); ++a) {
        for (const std::size_t b : network.getUser(a)->getFriends()) {
            if (a < b) {
                ++pairs;
                continue;
            }
            User* other = network.getUser(b);
            const std::vector<std::size_t> back = other ? other->getFriends() : std::vector<std::size_t>{};
            if (std::find(back.begin(), back.end(), a) == back.end()) {
                ++pairs;
            }
        }
    }
    return pairs;
}

// post: each line of text on to, behind prefix, so a multi-line store message
//       stays one diagnostic per line
void copyLines(std::ostream& to, const std::string& prefix, const std::string& text) {
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        to << prefix << line << "\n";
    }
}

// post: the whole pages in the file at path; 0 when its size cannot be read
std::uint64_t pagesOf(const std::string& path) {
    std::error_code ec;
    const std::uintmax_t bytes = std::filesystem::file_size(path, ec);
    return ec ? 0 : static_cast<std::uint64_t>(bytes / storage::kPageSize);
}

// post: the load arguments parsed into input; false for any other words,
//       which the caller reports as usage
bool parseLoadArgs(const std::vector<std::string>& args, LoadInput& input) {
    if (args.empty()) {
        return false;
    }
    const std::optional<bool> replace = optionalFlag(args, 1, "--replace");
    if (!replace) {
        return false;
    }
    input.file = args[0];
    input.replace = *replace;
    return true;
}

// DurableNetwork::replaceWith drops every user of the store, so a mistyped
// store path would lose data silently: a store that holds users is replaced
// only with --replace.
// post: whether the store may be replaced; false after the refusal on err
bool mayReplace(const Session& session, bool replace, std::ostream& err) {
    const std::size_t held = session.net.numUsers();
    if (held > 0 && !replace) {
        err << session.storePath << " holds " << held
            << " users; load replaces them only with --replace\n";
        return false;
    }
    return true;
}

// readUsers keeps the users read before it stops and drops unknown friend
// ids, so a file it reports problems for is refused whole rather than stored
// partly.
// post: input.file read into input.network; kExitInput after its diagnostics
int readLoadFile(LoadInput& input, std::ostream& err) {
    std::ostringstream diag;
    const auto readStarted = std::chrono::steady_clock::now();
    const int read = input.network.readUsers(input.file.c_str(), diag);
    input.readUs = benchdata::microsSince(readStarted);
    if (read != 0) {
        copyLines(err, "", diag.str());
        return kExitInput;
    }
    return kExitOk;
}

// The store check comes before the read, so a load onto a store that holds
// users fails at once without reading the file.
int cmdLoad(const Call& call) {
    // A load replaces the store whole, so a follower store refuses it on
    // every route: the argv form, the shell and any other caller.
    if (refuseOnReplica(call.session.storePath, call.command.name, call.err) != kExitOk) {
        return kExitUsage;
    }
    LoadInput input;
    if (!parseLoadArgs(call.args, input)) {
        return call.usage();
    }
    if (!mayReplace(call.session, input.replace, call.err)) {
        return kExitUsage;
    }
    const int read = readLoadFile(input, call.err);
    if (read != kExitOk) {
        return read;
    }
    return storeLoad(call.session, input, call.out, call.err);
}

// post: whether c is an ASCII control character
bool isControl(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return u < 0x20 || u == 0x7F;
}

// The name may hold spaces, as in tests/data/small_users.txt, so the last two
// words are the numbers and every word before them is the name. A users file
// holds one name per line, so a name word that holds a control character, or
// a name that is empty once its words are joined by single spaces, is refused
// before any write.
int cmdAddUser(const Call& call) {
    if (refuseOnReplica(call.session.storePath, call.command.name, call.err) != kExitOk) {
        return kExitUsage;
    }
    const std::optional<NewUser> user = parseAddUserArgs(call.args);
    if (!user) {
        return call.usage();
    }
    auto added = call.session.net.addUser(user->name, user->birthYear, user->zip);
    if (!added.ok()) {
        return call.storeError(added.status());
    }
    // Printed only after the store returned Ok: a printed 'added' line is a
    // durable change, which the kill -9 smokes count on.
    call.out << "added user id=" << added.value() << "\n";
    return kExitOk;
}

// The store refuses a self-friendship, an existing friendship and removing a
// missing one with a precise InvalidArgument message before it writes
// anything, so those cases are not checked here a second time.
int changeFriendship(const Call& call, bool add) {
    if (refuseOnReplica(call.session.storePath, call.command.name, call.err) != kExitOk) {
        return kExitUsage;
    }
    if (call.args.size() != 2) {
        return call.usage();
    }
    const std::optional<std::size_t> a = userArg(call, call.args[0]);
    if (!a) {
        return kExitUsage;
    }
    const std::optional<std::size_t> b = userArg(call, call.args[1]);
    if (!b) {
        return kExitUsage;
    }
    DurableNetwork& net = call.session.net;
    const Status changed = add ? net.addFriendship(*a, *b) : net.removeFriendship(*a, *b);
    if (!changed.ok()) {
        return call.storeError(changed);
    }
    call.out << (add ? "added" : "removed") << " friendship a=" << *a << " b=" << *b << "\n";
    return kExitOk;
}

int cmdAddFriend(const Call& call) {
    return changeFriendship(call, true);
}

int cmdRemoveFriend(const Call& call) {
    return changeFriendship(call, false);
}

int cmdPath(const Call& call) {
    if (call.args.size() != 2) {
        return call.usage();
    }
    const std::optional<std::size_t> from = userArg(call, call.args[0]);
    if (!from) {
        return kExitUsage;
    }
    const std::optional<std::size_t> to = userArg(call, call.args[1]);
    if (!to) {
        return kExitUsage;
    }
    const std::vector<std::size_t> path = call.session.net.shortestPath(*from, *to);
    call.out << "path from=" << *from << " to=" << *to
             << " hops=" << (path.empty() ? std::string("none") : std::to_string(path.size() - 1))
             << " ids=" << joinIds(path) << "\n";
    return kExitOk;
}

// distanceUser sets 'to' to -1 when no user is at that distance, so the target
// is read from the path: 'none' when the path is empty.
int cmdDistance(const Call& call) {
    if (call.args.size() != 2) {
        return call.usage();
    }
    const std::optional<std::size_t> from = userArg(call, call.args[0]);
    if (!from) {
        return kExitUsage;
    }
    const std::optional<std::uint64_t> distance = benchdata::parseWhole(call.args[1]);
    if (!distance) {
        return call.usage();
    }
    std::size_t to = 0;
    const std::vector<std::size_t> path =
        call.session.net.distanceUser(*from, to, static_cast<std::size_t>(*distance));
    call.out << "distance from=" << *from << " distance=" << *distance
             << " to=" << (path.empty() ? std::string("none") : std::to_string(path.back()))
             << " ids=" << joinIds(path) << "\n";
    return kExitOk;
}

int cmdGroups(const Call& call) {
    const std::optional<bool> list = optionalFlag(call.args, 0, "--list");
    if (!list) {
        return call.usage();
    }
    const std::vector<std::vector<std::size_t>> groups = call.session.net.groups();
    std::size_t largest = 0;
    for (const auto& group : groups) {
        largest = std::max(largest, group.size());
    }
    call.out << "groups count=" << groups.size() << " largest=" << largest << "\n";
    if (*list) {
        for (const auto& group : groups) {
            call.out << "group size=" << group.size() << " ids=" << joinIds(group) << "\n";
        }
    }
    return kExitOk;
}

int cmdSuggest(const Call& call) {
    if (call.args.size() != 1) {
        return call.usage();
    }
    const std::optional<std::size_t> who = userArg(call, call.args[0]);
    if (!who) {
        return kExitUsage;
    }
    std::size_t score = 0;
    const std::vector<std::size_t> ids = call.session.net.suggestFriends(*who, score);
    call.out << "suggest who=" << *who << " score=" << score << " ids=" << joinIds(ids) << "\n";
    return kExitOk;
}

const char* pathName(LookupPath path) {
    return path == LookupPath::Index ? "index" : "scan";
}

struct Lookup {
    std::size_t id;
    LookupPath path;
};

// post: the arguments of '<id> [--scan]'; nothing after printing a usage line
//       or 'unknown user <id>', both of which exit kExitUsage
std::optional<Lookup> lookupArgs(const Call& call) {
    const std::optional<bool> scan =
        call.args.empty() ? std::nullopt : optionalFlag(call.args, 1, "--scan");
    if (!scan) {
        call.usage();
        return std::nullopt;
    }
    const std::optional<std::size_t> id = userArg(call, call.args[0]);
    if (!id) {
        return std::nullopt;
    }
    return Lookup{*id, *scan ? LookupPath::Scan : LookupPath::Index};
}

int cmdFriends(const Call& call) {
    const std::optional<Lookup> lookup = lookupArgs(call);
    if (!lookup) {
        return kExitUsage;
    }
    const auto [id, path] = *lookup;
    auto friends = call.session.net.friendsOf(id, path);
    if (!friends.ok()) {
        return call.storeError(friends.status());
    }
    call.out << "friends id=" << id << " path=" << pathName(path)
             << " count=" << friends.value().size() << " ids=" << joinIds(friends.value()) << "\n";
    return kExitOk;
}

int cmdUser(const Call& call) {
    const std::optional<Lookup> lookup = lookupArgs(call);
    if (!lookup) {
        return kExitUsage;
    }
    const auto [id, path] = *lookup;
    const auto started = std::chrono::steady_clock::now();
    auto found = call.session.net.findUser(id, path);
    const std::uint64_t lookupNs = nanosSince(started);
    if (!found.ok()) {
        return call.storeError(found.status());
    }
    if (!found.value()) {
        call.err << call.session.storePath << ": user " << id
                 << " is in the network but not in the store\n";
        return kExitStore;
    }
    const storage::UserRow& row = *found.value();
    // findUser leaves the friend list empty, so the count comes from the graph.
    const std::size_t friends = call.session.net.network().getUser(id)->getFriends().size();
    // The name is the last field because it may hold spaces.
    call.out << "user id=" << row.id << " path=" << pathName(path) << " lookup_ns=" << lookupNs
             << " birth_year=" << row.birthYear << " zip=" << row.zip << " friends=" << friends
             << " name=" << row.name << "\n";
    return kExitOk;
}

int cmdStats(const Call& call) {
    if (!call.args.empty()) {
        return call.usage();
    }
    DurableNetwork& net = call.session.net;
    const std::string& path = call.session.storePath;
    call.out << "stats users=" << net.numUsers() << " friend_records=" << friendRecords(net.network())
             << " data_pages=" << pagesOf(path) << " index_pages=" << pagesOf(path + ".idx")
             << "\n";
    const storage::RecoveryReport& report = net.recovery();
    call.out << "open open_us=" << call.session.openUs
             << " records_replayed=" << report.recordsScanned
             << " images_applied=" << report.imagesApplied
             << " pages_repaired=" << report.pagesRepaired
             << " torn_bytes_cut=" << report.tornBytesCut
             << " index_rebuilt=" << report.indexRebuilt << "\n";
    return kExitOk;
}

int cmdVerify(const Call& call) {
    if (!call.args.empty()) {
        return call.usage();
    }
    const Status verified = call.session.net.verifyIndex();
    if (!verified.ok()) {
        return call.storeError(verified);
    }
    call.out << "verify index=ok\n";
    return kExitOk;
}

int cmdCheckpoint(const Call& call) {
    if (!call.args.empty()) {
        return call.usage();
    }
    const Status done = call.session.net.checkpoint();
    if (!done.ok()) {
        return call.storeError(done);
    }
    call.out << "checkpoint ok\n";
    return kExitOk;
}

int cmdHelp(const Call& call) {
    call.out << usageText();
    return kExitOk;
}

// The one list of commands: dispatch, isCommand and the help text read it.
const Command kCommands[] = {
    {"load", "<users-file> [--replace]", cmdLoad},
    {"add-user", "<name words...> <birth-year> <zip>", cmdAddUser},
    {"add-friend", "<a> <b>", cmdAddFriend},
    {"remove-friend", "<a> <b>", cmdRemoveFriend},
    {"path", "<from> <to>", cmdPath},
    {"distance", "<from> <distance>", cmdDistance},
    {"groups", "[--list]", cmdGroups},
    {"suggest", "<who>", cmdSuggest},
    {"friends", "<id> [--scan]", cmdFriends},
    {"user", "<id> [--scan]", cmdUser},
    {"stats", "", cmdStats},
    {"verify", "", cmdVerify},
    {"checkpoint", "", cmdCheckpoint},
    {"help", "", cmdHelp},
};

const Command* findCommand(const std::string& name) {
    for (const Command& command : kCommands) {
        if (name == command.name) {
            return &command;
        }
    }
    return nullptr;
}

}  // namespace

std::optional<NewUser> parseAddUserArgs(const std::vector<std::string>& args) {
    if (args.size() < 3) {
        return std::nullopt;
    }
    const std::size_t n = args.size();
    const std::optional<std::uint64_t> year = benchdata::parseWhole(args[n - 2]);
    const std::optional<std::uint64_t> zip = benchdata::parseWhole(args[n - 1]);
    if (!year || !zip) {
        return std::nullopt;
    }
    std::string name;
    for (std::size_t i = 0; i + 2 < n; ++i) {
        const std::string& arg = args[i];
        if (std::any_of(arg.begin(), arg.end(), isControl)) {
            return std::nullopt;
        }
        for (const std::string& word : splitWords(arg)) {
            if (!name.empty()) {
                name += " ";
            }
            name += word;
        }
    }
    if (name.empty()) {
        return std::nullopt;
    }
    return NewUser{name, static_cast<std::size_t>(*year), static_cast<std::size_t>(*zip)};
}

std::string usageLine(const std::string& name) {
    const Command* command = findCommand(name);
    if (command == nullptr) {
        return "usage: " + name + "\n";
    }
    return std::string("usage: ") + command->name + (command->args[0] != '\0' ? " " : "") +
           command->args + "\n";
}

std::vector<std::string> splitWords(const std::string& line) {
    std::vector<std::string> words;
    std::string word;
    for (const char c : line) {
        if (c == ' ' || c == '\t' || c == '\r') {
            if (!word.empty()) {
                words.push_back(word);
                word.clear();
            }
        } else {
            word += c;
        }
    }
    if (!word.empty()) {
        words.push_back(word);
    }
    return words;
}

bool isCommand(const std::string& name) {
    return findCommand(name) != nullptr;
}

bool pathPresent(const std::string& path) {
    std::error_code ec;
    return std::filesystem::symlink_status(path, ec).type() != std::filesystem::file_type::not_found;
}

bool storeExists(const std::string& store) {
    return pathPresent(store) || pathPresent(store + ".wal") || pathPresent(store + ".idx");
}

std::string noStoreLine(const std::string& store) {
    return store + ": no store at this path; only load creates a store\n";
}

int checkStoreForOpen(const std::string& store, std::ostream& err) {
    if (!storeExists(store)) {
        err << noStoreLine(store);
        return kExitStore;
    }
    if (!pathPresent(store)) {
        err << store << ": the data file is missing but " << store << ".wal or " << store
            << ".idx remains\n";
        return kExitStore;
    }
    return kExitOk;
}

int readLoadInput(const std::vector<std::string>& words, LoadInput& input, std::ostream& err) {
    const std::vector<std::string> args(words.begin() + 1, words.end());
    if (!parseLoadArgs(args, input)) {
        const Command& load = *findCommand("load");
        err << "usage: " << load.name << " " << load.args << "\n";
        return kExitUsage;
    }
    return readLoadFile(input, err);
}

int storeLoad(Session& session, LoadInput& input, std::ostream& out, std::ostream& err) {
    if (!mayReplace(session, input.replace, err)) {
        return kExitUsage;
    }
    const std::size_t users = input.network.numUsers();
    const std::uint64_t pairs = friendshipPairs(input.network);
    const std::uint64_t records = friendRecords(input.network);
    const auto storeStarted = std::chrono::steady_clock::now();
    const Status replaced = session.net.replaceWith(std::move(input.network));
    const std::uint64_t storeUs = benchdata::microsSince(storeStarted);
    if (!replaced.ok()) {
        err << replaced.message() << "\n";
        return kExitStore;
    }
    out << "load file=" << input.file << " users=" << users << " friendships=" << pairs
        << " friend_records=" << records << " read_us=" << input.readUs
        << " store_us=" << storeUs << "\n";
    return kExitOk;
}

int runCommand(Session& session, const std::vector<std::string>& words, std::ostream& out,
               std::ostream& err) {
    const Command* command = words.empty() ? nullptr : findCommand(words[0]);
    if (command == nullptr) {
        err << "usage: unknown command " << (words.empty() ? std::string() : words[0])
            << "; help lists the commands\n";
        return kExitUsage;
    }
    const std::vector<std::string> args(words.begin() + 1, words.end());
    const Call call{session, args, out, err, *command};
    return command->run(call);
}

namespace {

// post: the exit code of one shell line: a transaction line, or any other
//       command; an exception becomes kExitStore with its text in err
int runShellLine(Session& session, TxnState& txn, const std::vector<std::string>& words,
                 std::ostream& out, std::ostream& err) {
    int code = kExitStore;
    try {
        bool handled = false;
        // A transaction on a follower store could only end in writes, so it
        // is refused at begin, like the writes themselves.
        if (words[0] == "begin" && !txn.txn) {
            code = refuseOnReplica(session.storePath, "begin", err);
            handled = code != kExitOk;
        }
        if (!handled) {
            code = runTxnLine(txn, session, words, out, err, handled);
        }
        if (!handled) {
            code = runCommand(session, words, out, err);
        }
    } catch (const std::exception& e) {
        err << e.what() << "\n";
    }
    return code;
}

// Changes never committed are not kept, and the session says how many it
// dropped so the end of input never hides lost work.
void rollBackAtEnd(TxnState& txn, std::ostream& err) {
    const std::size_t dropped = txn.txn->changeCount();
    const storage::Status rolled = txn.txn->rollback();
    err << "rolled back changes=" << dropped << "\n";
    if (!rolled.ok()) {
        err << rolled.message() << "\n";
    }
    err.flush();
}

}  // namespace

int runShell(Session& session, std::istream& in, std::ostream& out, std::ostream& err,
             bool prompt) {
    bool failed = false;
    TxnState txn;
    std::string line;
    while (true) {
        if (prompt) {
            out << "graphstore> " << std::flush;
        }
        if (!std::getline(in, line)) {
            break;
        }
        const std::vector<std::string> words = splitWords(line);
        if (words.empty() || words[0][0] == '#') {
            continue;
        }
        if (words[0] == "quit" || words[0] == "exit") {
            break;
        }
        std::ostringstream lineErr;
        const int code = runShellLine(session, txn, words, out, lineErr);
        // Flushed per command so a line the shell printed is never lost in a
        // buffer when the process is killed.
        out.flush();
        copyLines(err, "error " + words[0] + ": ", lineErr.str());
        err.flush();
        if (code != kExitOk) {
            failed = true;
        }
    }
    if (txn.txn) {
        rollBackAtEnd(txn, err);
    }
    return failed ? kExitShellFailed : kExitOk;
}

// benchdata::seedNetwork builds the graph, so one seed gives the same graph
// here as in graphstore_graph_bench, graphstore_lookup and
// graphstore_read_threads. Network::writeUsers reports only a file it cannot
// open, not a failed write, so the file is read back and compared before the command reports success.
int generateUsersFile(const std::string& file, std::uint64_t users, std::uint64_t friendships,
                      std::uint64_t seed, std::ostream& out, std::ostream& err) {
    // Above 2^32 users the pair count would overflow u64.
    if (users == 0 || users > 0xFFFFFFFFu) {
        err << "usage: --users must be 1 to 4294967295, got " << users << "\n";
        return kExitUsage;
    }
    const std::uint64_t maxPairs = users * (users - 1) / 2;
    if (friendships > maxPairs) {
        err << "usage: --friendships " << friendships << " is above users*(users-1)/2 = "
            << maxPairs << "\n";
        return kExitUsage;
    }
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::symlink_status(file, ec))) {
        err << file << " exists; generate writes only a new file\n";
        return kExitUsage;
    }
    std::mt19937_64 rng(seed);
    Network network = benchdata::seedNetwork(rng, users, friendships);
    if (network.writeUsers(file.c_str()) != 0) {
        err << file << ": cannot write file\n";
        return kExitInput;
    }

    Network back;
    std::ostringstream diag;
    const int read = back.readUsers(file.c_str(), diag);
    copyLines(err, "", diag.str());
    if (read != 0 || back.numUsers() != users || friendRecords(back) != 2 * friendships) {
        err << file << ": the written file does not read back as " << users << " users and "
            << 2 * friendships << " friend records\n";
        return kExitInput;
    }
    out << "generated file=" << file << " users=" << users << " friendships=" << friendships
        << " friend_records=" << 2 * friendships << " seed=" << seed << "\n";
    return kExitOk;
}

std::string replicaPathFor(const std::string& store) {
    return store + ".replica";
}

int refuseOnReplica(const std::string& store, const std::string& command, std::ostream& err) {
    if (!pathPresent(replicaPathFor(store))) {
        return kExitOk;
    }
    err << command << ": refused: " << replicaPathFor(store)
        << " marks a read-only follower store; write through the leader\n";
    return kExitUsage;
}

std::string usageText() {
    std::string text =
        "usage: graphstore info\n"
        "       graphstore generate <users-file> --users N --friendships M --seed S\n"
        "       graphstore shell <store>\n"
        "       graphstore <command> <store> [args]\n"
        "commands:\n";
    for (const Command& command : kCommands) {
        text += "  ";
        text += command.name;
        if (command.args[0] != '\0') {
            text += " ";
            text += command.args;
        }
        text += "\n";
    }
    text += "shell: one command per line without the store; blank lines and lines starting with #"
            " are skipped; quit or exit ends it; begin, then add-user, add-friend and"
            " remove-friend lines, then commit makes those changes one transaction, and rollback"
            " drops them\n";
    return text;
}

}  // namespace graphstore::cli
