#ifndef GRAPHSTORE_TOOLS_CLI_COMMANDS_H
#define GRAPHSTORE_TOOLS_CLI_COMMANDS_H

// The commands of the graphstore program, kept apart from main so the tests
// can run them in process against ostringstreams and compare each answer with
// the Network method that gives it.

#include <cstdint>
#include <cstddef>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

#include "db/durable_network.h"
#include "graph/network.h"

namespace graphstore::cli {

// Exit codes. A shell session runs many commands in one process and can
// return only one code, so it returns kExitShellFailed and each failed line
// names its own reason on stderr.
inline constexpr int kExitOk = 0;
inline constexpr int kExitShellFailed = 1;
inline constexpr int kExitUsage = 2;
inline constexpr int kExitInput = 3;
inline constexpr int kExitStore = 4;

// One open store: its path as given, the open DurableNetwork and how long
// DurableNetwork::open took, which stats reports.
struct Session {
    std::string storePath;
    DurableNetwork& net;
    std::uint64_t openUs = 0;
};

// A load's arguments and its users file, read before the store is opened.
// load on a path with no store reads the file first, so a load refused for
// its arguments or its file creates no store file there.
struct LoadInput {
    std::string file;
    bool replace = false;
    Network network;
    std::uint64_t readUs = 0;
};

// pre: words[0] is load; the store is not among the words
// post: the arguments parsed and the users file read into input; kExitOk,
//       else kExitUsage after the usage line or kExitInput after every
//       diagnostic of the file on err
int readLoadInput(const std::vector<std::string>& words, LoadInput& input, std::ostream& err);

// post: the users of input stored in the session's store and the load line
//       on out, as the load command does after reading its file; kExitUsage
//       for a store that holds users without replace, kExitStore when the
//       store fails
int storeLoad(Session& session, LoadInput& input, std::ostream& out, std::ostream& err);

// post: the words of line, split on runs of spaces, tabs and carriage returns
std::vector<std::string> splitWords(const std::string& line);

// The arguments of add-user.
struct NewUser {
    std::string name;
    std::size_t birthYear = 0;
    std::size_t zip = 0;
};

// post: add-user's arguments, the name words before the birth year and zip
//       joined by single spaces; nothing when add-user would print its usage
//       line for them
std::optional<NewUser> parseAddUserArgs(const std::vector<std::string>& args);

// post: 'usage: <command> <its arguments>' and a line end, the line a
//       command prints for arguments it refuses
std::string usageLine(const std::string& name);

// post: whether name is one of the commands runCommand runs
bool isCommand(const std::string& name);

// pre: words[0] is the command; the store is not among the words
// post: the command's key=value lines on out and its errors on err; one of
//       the exit codes above
int runCommand(Session& session, const std::vector<std::string>& words, std::ostream& out,
               std::ostream& err);

// post: every line of in run as a command until quit, exit or the end of in;
//       a command that throws std::exception is reported on err as a failed
//       command and the next line runs; kExitShellFailed when any command
//       failed, else kExitOk
int runShell(Session& session, std::istream& in, std::ostream& out, std::ostream& err,
             bool prompt);

// post: file holds users users and friendships friendships drawn from seed
//       the way graphstore_lookup draws them, and the generated line is on
//       out; kExitUsage for an existing file or out-of-range sizes, kExitInput
//       when the file cannot be written or does not read back
int generateUsersFile(const std::string& file, std::uint64_t users, std::uint64_t friendships,
                      std::uint64_t seed, std::ostream& out, std::ostream& err);

// post: whether anything, a dangling symlink included, is at path; a path
//       whose status cannot be read counts as present, so
//       DurableNetwork::open reports why
bool pathPresent(const std::string& path);

// The data file, its log and its index each mark a store, so a lone lock
// file is not one.
// post: whether a data file, <store>.wal or <store>.idx is at store; a path
//       whose status cannot be read counts as present, so DurableNetwork::open
//       reports why
bool storeExists(const std::string& store);

// Every program that serves an existing store calls this before it opens
// anything there, for the message, and then opens with createIfMissing false,
// so a store removed between this check and the open is reported by the open
// as NotFound and never recreated.
// post: kExitOk when the data file is present; kExitStore after
//       '<store>: no store at this path; only load creates a store' on err
//       when storeExists is false, or after '<store>: the data file is
//       missing but <store>.wal or <store>.idx remains' when the log or index
//       is there without the data file
int checkStoreForOpen(const std::string& store, std::ostream& err);

// post: '<store>: no store at this path; only load creates a store' with its
//       line end, the one text checkStoreForOpen and a NotFound open print
std::string noStoreLine(const std::string& store);

// A follower server writes <store>.replica after it installs a snapshot, and
// a store with that marker takes changes only from its leader: a local write
// would make it diverge from the leader's history.
// post: store + ".replica"
std::string replicaPathFor(const std::string& store);

// post: kExitOk when no replica marker is beside store; kExitUsage after
//       '<command>: refused: <store>.replica marks a read-only follower
//       store; write through the leader' on err when it is
int refuseOnReplica(const std::string& store, const std::string& command, std::ostream& err);

// post: the usage text, one line per argv form and shell command
std::string usageText();

}  // namespace graphstore::cli

#endif
