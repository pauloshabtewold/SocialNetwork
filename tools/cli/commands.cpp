#include "commands.h"

namespace graphstore::cli {

std::vector<std::string> splitWords(const std::string&) {
    return {};
}

int runCommand(Session&, const std::vector<std::string>&, std::ostream&, std::ostream&) {
    return 0;
}

int runShell(Session&, std::istream&, std::ostream&, std::ostream&, bool) {
    return 0;
}

int generateUsersFile(const std::string&, std::uint64_t, std::uint64_t, std::uint64_t,
                      std::ostream&, std::ostream&) {
    return 0;
}

std::string usageText() {
    return {};
}

}  // namespace graphstore::cli
