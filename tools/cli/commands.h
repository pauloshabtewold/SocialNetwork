#ifndef GRAPHSTORE_TOOLS_CLI_COMMANDS_H
#define GRAPHSTORE_TOOLS_CLI_COMMANDS_H

// The commands of the graphstore program, kept apart from main so the tests
// can run them in process against ostringstreams and compare each answer with
// the Network method that gives it.

#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

#include "db/durable_network.h"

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

// post: the words of line, split on runs of spaces, tabs and carriage returns
std::vector<std::string> splitWords(const std::string& line);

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

// post: the usage text, one line per argv form and shell command
std::string usageText();

}  // namespace graphstore::cli

#endif
