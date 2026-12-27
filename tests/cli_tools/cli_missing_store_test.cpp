// Runs the built graphstore program on store paths that do not exist: only
// load may create a store there, every other command fails naming the path,
// and a refused load leaves no file behind.

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "commands.h"

extern char** environ;

namespace {

namespace fs = std::filesystem;

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_missing_store_" + std::to_string(rng()));
        fs::create_directories(path_ / "store");
        fs::create_directories(path_ / "io");
    }
    ~ScratchDir() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    // The directory the store lives in; the program's output goes elsewhere,
    // so this directory holds only files the program created for the store.
    fs::path storeDir() const { return path_ / "store"; }
    fs::path ioDir() const { return path_ / "io"; }

private:
    fs::path path_;
};

struct ProgramResult {
    int code = -1;
    std::string out;
    std::string err;
};

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string dataFile(const std::string& name) {
    return std::string(GRAPHSTORE_TEST_DATA_DIR) + "/" + name;
}

// One started graphstore process and the files its stdout and stderr go to.
struct Started {
    pid_t pid = -1;
    std::string outPath;
    std::string errPath;
    std::string error;
};

// post: graphstore started with args, its stdout and stderr in files of the
//       io directory named after tag
Started startGraphstore(const ScratchDir& dir, const std::vector<std::string>& args,
                        const std::string& tag) {
    const std::string program = GRAPHSTORE_CLI_PROGRAM;
    Started started;
    started.outPath = (dir.ioDir() / (tag + "out")).string();
    started.errPath = (dir.ioDir() / (tag + "err")).string();
    std::vector<std::string> words{program};
    words.insert(words.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (std::string& word : words) {
        argv.push_back(word.data());
    }
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, started.outPath.c_str(),
                                     O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, started.errPath.c_str(),
                                     O_WRONLY | O_CREAT | O_TRUNC, 0644);
    const int spawned =
        posix_spawn(&started.pid, program.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (spawned != 0) {
        started.pid = -1;
        started.error = "posix_spawn failed: " + std::to_string(spawned);
    }
    return started;
}

// post: the exit code, stdout and stderr of the started process once it ended
ProgramResult finishGraphstore(const Started& started) {
    ProgramResult result;
    if (started.pid < 0) {
        result.err = started.error;
        return result;
    }
    int status = 0;
    if (waitpid(started.pid, &status, 0) != started.pid) {
        result.err = "waitpid failed";
        return result;
    }
    result.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    result.out = readFile(started.outPath);
    result.err = readFile(started.errPath);
    return result;
}

// post: graphstore run with args, its exit code and its stdout and stderr
ProgramResult runGraphstore(const ScratchDir& dir, const std::vector<std::string>& args) {
    return finishGraphstore(startGraphstore(dir, args, ""));
}

// post: the names of the entries in dir
std::set<std::string> entriesOf(const fs::path& dir) {
    std::set<std::string> names;
    for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
        names.insert(entry.path().filename().string());
    }
    return names;
}

// post: every file in dir but the lock file, mapped to its bytes
std::map<std::string, std::string> storeSnapshot(const fs::path& dir) {
    std::map<std::string, std::string> files;
    for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
        const std::string name = entry.path().filename().string();
        if (entry.path().extension() == ".lock") {
            continue;
        }
        files[name] = readFile(entry.path());
    }
    return files;
}

// post: the command names of the usage text, one per '  <name>' line
std::set<std::string> commandNames() {
    std::set<std::string> names;
    std::istringstream lines(graphstore::cli::usageText());
    std::string line;
    while (std::getline(lines, line)) {
        if (line.rfind("  ", 0) == 0 && line.size() > 2 && line[2] != ' ') {
            std::istringstream words(line);
            std::string name;
            words >> name;
            names.insert(name);
        }
    }
    return names;
}

// Every command but load, with arguments it would accept on a store that
// holds the small users file.
const std::map<std::string, std::vector<std::string>>& nonLoadCalls() {
    static const std::map<std::string, std::vector<std::string>> calls = {
        {"add-user", {"Ann", "Lee", "1990", "10001"}},
        {"add-friend", {"0", "1"}},
        {"remove-friend", {"0", "1"}},
        {"path", {"0", "1"}},
        {"distance", {"0", "1"}},
        {"groups", {}},
        {"suggest", {"0"}},
        {"friends", {"0"}},
        {"user", {"0"}},
        {"stats", {}},
        {"verify", {}},
        {"checkpoint", {}},
        {"help", {}},
    };
    return calls;
}

TEST(MissingStore, D9_everyCommandButLoadIsCovered) {
    std::set<std::string> expected = commandNames();
    ASSERT_EQ(expected.erase("load"), 1u);
    std::set<std::string> covered;
    for (const auto& [name, args] : nonLoadCalls()) {
        covered.insert(name);
    }
    EXPECT_EQ(covered, expected);
}

TEST(MissingStore, D9_nonLoadCommandOnMissingPathFailsAndCreatesNothing) {
    ScratchDir dir;
    const std::string store = (dir.storeDir() / "mistyped.gsdb").string();
    for (const auto& [name, args] : nonLoadCalls()) {
        std::vector<std::string> argv{name, store};
        argv.insert(argv.end(), args.begin(), args.end());
        const ProgramResult result = runGraphstore(dir, argv);
        EXPECT_NE(result.code, 0) << name << " exited 0 on a missing store path";
        EXPECT_NE(result.err.find(store), std::string::npos)
            << name << " stderr does not name the path: " << result.err;
        EXPECT_NE(result.err.find("no store"), std::string::npos)
            << name << " stderr does not say there is no store: " << result.err;
        EXPECT_EQ(result.out, "") << name;
        EXPECT_EQ(entriesOf(dir.storeDir()), std::set<std::string>{})
            << name << " created files on a missing store path";
    }
}

TEST(MissingStore, D9_shellOnMissingPathFailsAndCreatesNothing) {
    ScratchDir dir;
    const std::string store = (dir.storeDir() / "mistyped.gsdb").string();
    const ProgramResult result = runGraphstore(dir, {"shell", store});
    EXPECT_NE(result.code, 0) << "shell exited 0 on a missing store path";
    EXPECT_NE(result.err.find(store), std::string::npos)
        << "shell stderr does not name the path: " << result.err;
    EXPECT_NE(result.err.find("no store"), std::string::npos)
        << "shell stderr does not say there is no store: " << result.err;
    EXPECT_EQ(entriesOf(dir.storeDir()), std::set<std::string>{})
        << "shell created files on a missing store path";
}

TEST(MissingStore, D9_loadOnMissingPathCreatesTheStore) {
    ScratchDir dir;
    const std::string store = (dir.storeDir() / "new.gsdb").string();
    const ProgramResult load = runGraphstore(dir, {"load", store, dataFile("small_users.txt")});
    ASSERT_EQ(load.code, 0) << load.err;
    EXPECT_EQ(load.out.rfind("load file=", 0), 0u) << load.out;
    EXPECT_TRUE(fs::exists(store));
    const ProgramResult stats = runGraphstore(dir, {"stats", store});
    ASSERT_EQ(stats.code, 0) << stats.err;
    EXPECT_EQ(stats.out.rfind("stats users=9 friend_records=14 ", 0), 0u) << stats.out;
}

TEST(MissingStore, D9_refusedLoadOnMissingPathRemovesItsFiles) {
    ScratchDir dir;
    const std::string store = (dir.storeDir() / "new.gsdb").string();
    const std::string badId = dataFile("defects/bad_id_users.txt");
    const std::string dangling = dataFile("defects/dangling_friend_users.txt");
    const std::string absent = (dir.ioDir() / "no_such_users.txt").string();
    for (const std::string& file : {badId, dangling, absent}) {
        const ProgramResult load = runGraphstore(dir, {"load", store, file});
        EXPECT_EQ(load.code, 3) << file << ": " << load.err;
        EXPECT_NE(load.err.find(file), std::string::npos) << load.err;
        EXPECT_EQ(entriesOf(dir.storeDir()), std::set<std::string>{})
            << "a refused load of " << file << " left files on a new store path";
    }
    const ProgramResult usage = runGraphstore(dir, {"load", store});
    EXPECT_EQ(usage.code, 2) << usage.err;
    EXPECT_EQ(entriesOf(dir.storeDir()), std::set<std::string>{})
        << "a load with no users file left files on a new store path";
}

// post: a store at store loaded from the small users file with its data
//       file and the sidecars not named in keep removed
void storeWithOnly(const ScratchDir& dir, const std::string& store,
                   const std::set<std::string>& keep) {
    ASSERT_EQ(runGraphstore(dir, {"load", store, dataFile("small_users.txt")}).code, 0);
    for (const std::string& suffix : {"", ".wal", ".idx", ".lock"}) {
        if (keep.count(suffix) == 0) {
            fs::remove(store + suffix);
        }
    }
}

TEST(MissingStore, D9_lostDataFileBesideLogOrIndexIsRefusedAndCreatesNothing) {
    for (const std::string& kept : {".wal", ".idx"}) {
        ScratchDir dir;
        const std::string store = (dir.storeDir() / "lost.gsdb").string();
        storeWithOnly(dir, store, {kept});
        const std::set<std::string> names = entriesOf(dir.storeDir());
        ASSERT_EQ(names, std::set<std::string>{"lost.gsdb" + kept});
        std::map<std::string, std::vector<std::string>> calls = nonLoadCalls();
        calls["shell"] = {};
        for (const auto& [name, args] : calls) {
            std::vector<std::string> argv{name, store};
            argv.insert(argv.end(), args.begin(), args.end());
            const ProgramResult result = runGraphstore(dir, argv);
            EXPECT_EQ(result.code, 4) << kept << " " << name << ": " << result.err;
            EXPECT_NE(result.err.find(store + ": the data file is missing but "),
                      std::string::npos)
                << kept << " " << name << ": " << result.err;
            EXPECT_EQ(entriesOf(dir.storeDir()), names) << kept << " " << name;
        }
        const std::vector<std::vector<std::string>> loads{
            {"load", store, dataFile("small_users.txt")},
            {"load", store, dataFile("defects/bad_id_users.txt")},
            {"load", store}};
        for (const std::vector<std::string>& argv : loads) {
            const std::string shape = kept + " load with " + std::to_string(argv.size() - 2) +
                                      " file argument(s) " + argv.back();
            const ProgramResult result = runGraphstore(dir, argv);
            EXPECT_EQ(result.code, 4) << shape << ": " << result.err;
            EXPECT_NE(result.err.find(store + ": the data file is missing but " + store +
                                      ".wal or " + store + ".idx remains\n"),
                      std::string::npos)
                << shape << ": " << result.err;
            EXPECT_EQ(entriesOf(dir.storeDir()), names) << shape;
        }
    }
}

TEST(MissingStore, D9_loadRefusedOnDanglingLinkOrDirectoryLeavesNoLockFile) {
    ScratchDir dir;
    const std::string link = (dir.storeDir() / "link.gsdb").string();
    fs::create_symlink(dir.storeDir() / "nowhere.gsdb", link);
    const std::string folder = (dir.storeDir() / "folder.gsdb").string();
    fs::create_directory(folder);
    const std::set<std::string> names = entriesOf(dir.storeDir());
    for (const std::string& store : {link, folder}) {
        const ProgramResult load = runGraphstore(dir, {"load", store, dataFile("small_users.txt")});
        EXPECT_EQ(load.code, 4) << store << ": " << load.err;
        EXPECT_EQ(entriesOf(dir.storeDir()), names) << "a refused load on " << store;
    }
}

// Two loads of one users file start together on a path with no store. One
// wins the store's lock and stores the file; the other must fail without
// touching the winner's files. The race is run a bounded number of times so
// both orders of the two opens are likely to occur.
TEST(MissingStore, D9_concurrentLoadsOnNewPathKeepTheWinnersStore) {
    ScratchDir dir;
    const std::string users = (dir.ioDir() / "users.txt").string();
    const ProgramResult generated = runGraphstore(
        dir, {"generate", users, "--users", "20000", "--friendships", "40000", "--seed", "7"});
    ASSERT_EQ(generated.code, 0) << generated.err;
    constexpr int kRounds = 10;
    for (int round = 0; round < kRounds; ++round) {
        const std::string store =
            (dir.storeDir() / ("race" + std::to_string(round) + ".gsdb")).string();
        const Started first = startGraphstore(dir, {"load", store, users}, "a");
        const Started second = startGraphstore(dir, {"load", store, users}, "b");
        const ProgramResult a = finishGraphstore(first);
        const ProgramResult b = finishGraphstore(second);
        EXPECT_EQ((a.code == 0 ? 1 : 0) + (b.code == 0 ? 1 : 0), 1)
            << "round " << round << ": exits " << a.code << " and " << b.code << "\n"
            << a.err << b.err;
        const ProgramResult stats = runGraphstore(dir, {"stats", store});
        EXPECT_EQ(stats.code, 0) << "round " << round << ": " << stats.err;
        EXPECT_EQ(stats.out.rfind("stats users=20000 friend_records=80000 ", 0), 0u)
            << "round " << round << ": " << stats.out;
    }
}

TEST(MissingStore, D9_refusedLoadOnExistingStoreLeavesItsFiles) {
    ScratchDir dir;
    const std::string store = (dir.storeDir() / "kept.gsdb").string();
    ASSERT_EQ(runGraphstore(dir, {"load", store, dataFile("small_users.txt")}).code, 0);
    ASSERT_EQ(runGraphstore(dir, {"stats", store}).code, 0);
    const std::set<std::string> names = entriesOf(dir.storeDir());
    const std::map<std::string, std::string> before = storeSnapshot(dir.storeDir());
    ASSERT_FALSE(before.empty());

    const std::string badId = dataFile("defects/bad_id_users.txt");
    const ProgramResult load = runGraphstore(dir, {"load", store, badId, "--replace"});
    EXPECT_EQ(load.code, 3) << load.err;
    EXPECT_EQ(entriesOf(dir.storeDir()), names);
    EXPECT_EQ(storeSnapshot(dir.storeDir()), before);
    const ProgramResult stats = runGraphstore(dir, {"stats", store});
    ASSERT_EQ(stats.code, 0) << stats.err;
    EXPECT_EQ(stats.out.rfind("stats users=9 friend_records=14 ", 0), 0u) << stats.out;
}

}  // namespace
