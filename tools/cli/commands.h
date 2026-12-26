#ifndef GRAPHSTORE_TOOLS_CLI_COMMANDS_H
#define GRAPHSTORE_TOOLS_CLI_COMMANDS_H

#include <cstdint>
#include <istream>
#include <ostream>
#include <string>
#include <vector>

#include "db/durable_network.h"

namespace graphstore::cli {

struct Session {
    std::string storePath;
    DurableNetwork& net;
    std::uint64_t openUs;
};

inline constexpr int kExitOk = 0;
inline constexpr int kExitShellFailed = 1;
inline constexpr int kExitUsage = 2;
inline constexpr int kExitInput = 3;
inline constexpr int kExitStore = 4;

std::vector<std::string> splitWords(const std::string& line);

int runCommand(Session& session, const std::vector<std::string>& words, std::ostream& out,
               std::ostream& err);

int runShell(Session& session, std::istream& in, std::ostream& out, std::ostream& err,
             bool prompt);

int generateUsersFile(const std::string& file, std::uint64_t users, std::uint64_t friendships,
                      std::uint64_t seed, std::ostream& out, std::ostream& err);

std::string usageText();

}  // namespace graphstore::cli

#endif
