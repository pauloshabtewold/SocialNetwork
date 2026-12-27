// graphstore: a command-line tool and interactive shell over DurableNetwork.
//
//   graphstore info
//   graphstore generate <users-file> --users N --friendships M --seed S
//   graphstore shell <store>
//   graphstore <command> <store> [args]
//
// The mode comes first and the store second, as in graphstore_crash, so a
// store named like a command is never ambiguous, and a shell line is the
// argv form without the store.
//
// Exit codes: 0 done, 1 a shell session in which a command failed, 2 usage or
// a bad argument, 3 a users file with problems, 4 a store error.

#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "bench_data.h"
#include "commands.h"
#include "db/durable_network.h"
#include "storage/status.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::cli::kExitInput;
using graphstore::cli::kExitOk;
using graphstore::cli::LoadInput;
using graphstore::cli::kExitStore;
using graphstore::cli::kExitUsage;
using graphstore::cli::Session;
using graphstore::storage::Status;

int usage() {
    std::cerr << graphstore::cli::usageText();
    return kExitUsage;
}

// post: generate's three flags, each given once in any order, parsed and
//       passed to generateUsersFile; usage for anything else
int generate(int argc, char** argv) {
    if (argc != 9) {
        return usage();
    }
    const char* flags[3] = {"--users", "--friendships", "--seed"};
    std::optional<std::uint64_t> values[3];
    for (int i = 3; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::optional<std::uint64_t> value = graphstore::benchdata::parseWhole(argv[i + 1]);
        bool matched = false;
        for (int f = 0; f < 3; ++f) {
            if (flag == flags[f] && !values[f] && value) {
                values[f] = value;
                matched = true;
            }
        }
        if (!matched) {
            return usage();
        }
    }
    // generateUsersFile prints its generated line last, so an exception
    // leaves no success line.
    try {
        return graphstore::cli::generateUsersFile(argv[2], *values[0], *values[1], *values[2],
                                                  std::cout, std::cerr);
    } catch (const std::exception& e) {
        std::cerr << argv[2] << ": " << e.what() << "\n";
        return kExitInput;
    }
}

// post: whether anything is at path; a path whose status cannot be read
//       counts as present, so DurableNetwork::open reports why
bool pathPresent(const std::string& path) {
    std::error_code ec;
    return std::filesystem::symlink_status(path, ec).type() != std::filesystem::file_type::not_found;
}

// post: whether a regular file, not a symlink, is at path
bool regularFile(const std::string& path) {
    std::error_code ec;
    return std::filesystem::symlink_status(path, ec).type() == std::filesystem::file_type::regular;
}

// The data file, its log and its index each mark a store, so a lone lock
// file is not one. DurableNetwork::open reports a missing data file only when
// the log holds records and otherwise writes a new empty one, so runOnExisting
// refuses a store whose data file is gone before it opens anything.
bool storeExists(const std::string& store) {
    return pathPresent(store) || pathPresent(store + ".wal") || pathPresent(store + ".idx");
}

// DurableNetwork::open creates <store>.lock before it checks anything else,
// so a load refused at open leaves one. It is removed only while this
// process holds its flock, so no other process is using it, and only when no
// data file, log or index is a regular file beside it, so it guards no store.
void removeUnusedLock(const std::string& store) {
    const std::string lockPath = store + ".lock";
    const int fd = ::open(lockPath.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0 && !regularFile(store) &&
        !regularFile(store + ".wal") && !regularFile(store + ".idx")) {
        std::error_code ec;
        std::filesystem::remove(lockPath, ec);
        if (ec) {
            std::cerr << lockPath << ": cannot remove: " << ec.message() << "\n";
        }
    }
    ::close(fd);
}

// One process opens exactly one DurableNetwork and closes it on every path,
// an exception from a command included, so the flock on <store>.lock is
// released before the process exits. Opening a path where no store exists
// creates an empty store there, so only load reaches it on such a path. With
// input, the store gets the users load read before the open.
int runOnStore(const std::string& store, const std::vector<std::string>& words, bool shell,
               LoadInput* input) {
    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableNetwork::open(store);
    const std::uint64_t openUs = graphstore::benchdata::microsSince(started);
    if (!opened.ok()) {
        std::cerr << opened.status().message() << "\n";
        return kExitStore;
    }
    DurableNetwork& net = *opened.value();
    Session session{store, net, openUs};
    int code = kExitStore;
    try {
        if (input != nullptr) {
            code = graphstore::cli::storeLoad(session, *input, std::cout, std::cerr);
        } else if (shell) {
            code = graphstore::cli::runShell(session, std::cin, std::cout, std::cerr,
                                             isatty(STDIN_FILENO) == 1);
        } else {
            code = graphstore::cli::runCommand(session, words, std::cout, std::cerr);
        }
    } catch (const std::exception& e) {
        std::cerr << store << ": " << e.what() << "\n";
        code = kExitStore;
    }
    std::cout.flush();
    const Status closed = net.close();
    if (!closed.ok()) {
        std::cerr << closed.message() << "\n";
        return kExitStore;
    }
    return code;
}

// post: exit 4 with a line naming store, before any file is opened, when a
//       log or index is at store but its data file is not
int refuseLostDataFile(const std::string& store) {
    std::cerr << store << ": the data file is missing but " << store << ".wal or " << store
              << ".idx remains\n";
    return kExitStore;
}

// A load on a path with no store reads its users file before it opens the
// store, so a load refused for its arguments or its file creates nothing
// there and no file of another process's store is ever removed. A refused
// load also removes a lock file it created that guards no store. A load on a
// store whose data file is lost is refused before the open, which would write
// a new empty data file and hide the loss.
int runLoad(const std::string& store, const std::vector<std::string>& words) {
    if (storeExists(store) && !pathPresent(store)) {
        return refuseLostDataFile(store);
    }
    const bool lockWasAbsent = !pathPresent(store + ".lock");
    int code = kExitOk;
    if (storeExists(store)) {
        code = runOnStore(store, words, false, nullptr);
    } else {
        LoadInput input;
        try {
            code = graphstore::cli::readLoadInput(words, input, std::cerr);
        } catch (const std::exception& e) {
            std::cerr << store << ": " << e.what() << "\n";
            code = kExitStore;
        }
        if (code != kExitOk) {
            return code;
        }
        code = runOnStore(store, words, false, &input);
    }
    if (code != kExitOk && lockWasAbsent) {
        removeUnusedLock(store);
    }
    return code;
}

// post: a store at store opened and words or the shell run on it; exit 4
//       with a line naming store when no store is there, before any file is
//       opened
int runOnExisting(const std::string& store, const std::vector<std::string>& words, bool shell) {
    if (!storeExists(store)) {
        std::cerr << store << ": no store at this path; only load creates a store\n";
        return kExitStore;
    }
    if (!pathPresent(store)) {
        return refuseLostDataFile(store);
    }
    return runOnStore(store, words, shell, nullptr);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        return usage();
    }
    const std::string mode = argv[1];
    if (mode == "info" && argc == 2) {
        return graphstore::benchdata::printInfo();
    }
    if (mode == "generate") {
        return generate(argc, argv);
    }
    if (mode == "shell" && argc == 3) {
        return runOnExisting(argv[2], {}, true);
    }
    // An unknown command is refused before the store is opened, and only
    // load opens a path where no store exists, so a mistyped command or store
    // path never creates a store; shell refuses such a path too.
    if (argc >= 3 && mode != "shell" && graphstore::cli::isCommand(mode)) {
        const std::string store = argv[2];
        std::vector<std::string> words{mode};
        for (int i = 3; i < argc; ++i) {
            words.emplace_back(argv[i]);
        }
        if (mode == "load") {
            return runLoad(store, words);
        }
        return runOnExisting(store, words, false);
    }
    return usage();
}
