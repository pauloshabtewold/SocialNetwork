#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "bench_data.h"
#include "commands.h"
#include "db/durable_network.h"
#include "network.h"
#include "storage/page.h"
#include "user.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::cli::generateUsersFile;
using graphstore::cli::runCommand;
using graphstore::cli::runShell;
using graphstore::cli::Session;

namespace fs = std::filesystem;

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_cli_test_" + std::to_string(rng()));
        fs::create_directories(path_);
    }
    ~ScratchDir() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

std::string dataFile(const std::string& name) {
    return std::string(GRAPHSTORE_TEST_DATA_DIR) + "/" + name;
}

std::vector<std::string> linesOf(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        lines.push_back(line);
    }
    return lines;
}

std::string idList(const std::vector<std::size_t>& ids) {
    if (ids.empty()) {
        return "none";
    }
    std::string text;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        text += (i == 0 ? "" : ",") + std::to_string(ids[i]);
    }
    return text;
}

// The value after "key=" with its digits replaced by T, so a timing field
// compares as a field that holds a number.
std::string maskNumber(std::string line, const std::string& key) {
    const std::string marker = " " + key + "=";
    const std::size_t at = line.find(marker);
    if (at == std::string::npos) {
        return line;
    }
    const std::size_t start = at + marker.size();
    std::size_t end = start;
    while (end < line.size() && std::isdigit(static_cast<unsigned char>(line[end]))) {
        ++end;
    }
    if (end == start) {
        return line;
    }
    return line.substr(0, start) + "T" + line.substr(end);
}

struct CommandResult {
    int code;
    std::string out;
    std::string err;
};

CommandResult run(Session& session, const std::vector<std::string>& words) {
    std::ostringstream out;
    std::ostringstream err;
    const int code = runCommand(session, words, out, err);
    return {code, out.str(), err.str()};
}

std::unique_ptr<Network> loadOracle(const std::string& file) {
    auto network = std::make_unique<Network>();
    std::ostringstream diag;
    EXPECT_EQ(network->readUsers(file.c_str(), diag), 0) << diag.str();
    return network;
}

std::vector<std::size_t> sortedFriends(Network& network, std::size_t id) {
    std::vector<std::size_t> friends = network.getUser(id)->getFriends();
    std::sort(friends.begin(), friends.end());
    return friends;
}

// The ids after " ids=" in a friends line, sorted, so the index and the scan
// path compare as friend sets.
std::vector<std::size_t> idsField(const std::string& line) {
    std::vector<std::size_t> ids;
    const std::size_t at = line.find(" ids=");
    if (at == std::string::npos) {
        return ids;
    }
    const std::string list = line.substr(at + 5);
    if (list == "none") {
        return ids;
    }
    std::istringstream in(list);
    std::string item;
    while (std::getline(in, item, ',')) {
        ids.push_back(std::stoull(item));
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

std::string readFileBytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

class OpenStore {
public:
    explicit OpenStore(const fs::path& dir) : path_((dir / "store.gsdb").string()) {
        auto opened = DurableNetwork::open(path_);
        EXPECT_TRUE(opened.ok()) << opened.status().message();
        if (opened.ok()) {
            net_ = std::move(opened).value();
        }
    }
    ~OpenStore() {
        if (net_) {
            (void)net_->close();
        }
    }
    OpenStore(const OpenStore&) = delete;
    OpenStore& operator=(const OpenStore&) = delete;

    bool ok() const { return net_ != nullptr; }
    const std::string& path() const { return path_; }
    DurableNetwork& net() { return *net_; }
    Session session() { return Session{path_, *net_, 0}; }

private:
    std::string path_;
    std::unique_ptr<DurableNetwork> net_;
};

// M-001-S1-nqlr normal: every one-shot command on a store loaded from
// tests/data/small_users.txt prints key=value lines whose answers equal the
// Network methods on the same file (oracle), and generate with seed 7 writes
// the rows benchdata makeUsers and randomPairs give for seed 7; each exits 0.
TEST(CliCommands, M_001_S1_sxcl) {
    ScratchDir dir;
    OpenStore store(dir.path());
    ASSERT_TRUE(store.ok());
    Session session = store.session();
    const std::string file = dataFile("small_users.txt");
    std::unique_ptr<Network> oracle = loadOracle(file);
    const std::size_t users = oracle->numUsers();
    ASSERT_EQ(users, 9u);

    CommandResult loaded = run(session, {"load", file});
    ASSERT_EQ(loaded.code, 0) << loaded.err;
    EXPECT_EQ(maskNumber(maskNumber(loaded.out, "read_us"), "store_us"),
              "load file=" + file + " users=9 friendships=7 friend_records=14 read_us=T store_us=T\n");
    ASSERT_EQ(store.net().numUsers(), 9u);

    for (std::size_t from = 0; from < users; ++from) {
        for (std::size_t to = 0; to < users; ++to) {
            const std::vector<std::size_t> ids = oracle->shortestPath(from, to);
            const std::string hops = ids.empty() ? "none" : std::to_string(ids.size() - 1);
            CommandResult path = run(session, {"path", std::to_string(from), std::to_string(to)});
            EXPECT_EQ(path.code, 0) << path.err;
            EXPECT_EQ(path.out, "path from=" + std::to_string(from) + " to=" + std::to_string(to) +
                                    " hops=" + hops + " ids=" + idList(ids) + "\n");
        }
        for (std::size_t distance = 1; distance <= 4; ++distance) {
            std::size_t to = 0;
            const std::vector<std::size_t> ids = oracle->distanceUser(from, to, distance);
            const std::string toText = to == static_cast<std::size_t>(-1) ? "none" : std::to_string(to);
            CommandResult answer = run(session, {"distance", std::to_string(from), std::to_string(distance)});
            EXPECT_EQ(answer.code, 0) << answer.err;
            EXPECT_EQ(answer.out, "distance from=" + std::to_string(from) +
                                      " distance=" + std::to_string(distance) + " to=" + toText +
                                      " ids=" + idList(ids) + "\n");
        }
        std::size_t score = 0;
        const std::vector<std::size_t> suggested = oracle->suggestFriends(from, score);
        CommandResult suggest = run(session, {"suggest", std::to_string(from)});
        EXPECT_EQ(suggest.code, 0) << suggest.err;
        EXPECT_EQ(suggest.out, "suggest who=" + std::to_string(from) + " score=" +
                                   std::to_string(score) + " ids=" + idList(suggested) + "\n");

        User* user = oracle->getUser(from);
        for (const auto& [flag, pathName] :
             std::vector<std::pair<std::string, std::string>>{{"", "index"}, {"--scan", "scan"}}) {
            std::vector<std::string> words = {"friends", std::to_string(from)};
            std::vector<std::string> userWords = {"user", std::to_string(from)};
            if (!flag.empty()) {
                words.push_back(flag);
                userWords.push_back(flag);
            }
            const std::vector<std::size_t> friends = sortedFriends(*oracle, from);
            CommandResult listed = run(session, words);
            EXPECT_EQ(listed.code, 0) << listed.err;
            const std::string prefix = "friends id=" + std::to_string(from) + " path=" + pathName +
                                       " count=" + std::to_string(friends.size()) + " ids=";
            EXPECT_EQ(listed.out.rfind(prefix, 0), 0u) << listed.out;
            ASSERT_FALSE(listed.out.empty());
            EXPECT_EQ(listed.out.back(), '\n');
            EXPECT_EQ(linesOf(listed.out).size(), 1u) << listed.out;
            EXPECT_EQ(idsField(linesOf(listed.out).empty() ? "" : linesOf(listed.out)[0]), friends)
                << listed.out;
            if (friends.empty()) {
                EXPECT_EQ(listed.out, prefix + "none\n");
            }

            CommandResult shown = run(session, userWords);
            EXPECT_EQ(shown.code, 0) << shown.err;
            EXPECT_EQ(maskNumber(shown.out, "lookup_ns"),
                      "user id=" + std::to_string(from) + " path=" + pathName +
                          " lookup_ns=T birth_year=" + std::to_string(user->getYear()) +
                          " zip=" + std::to_string(user->getZip()) +
                          " friends=" + std::to_string(friends.size()) + " name=" + user->getName() +
                          "\n");
        }
    }

    const std::vector<std::vector<std::size_t>> groups = oracle->groups();
    std::size_t largest = 0;
    for (const auto& group : groups) {
        largest = std::max(largest, group.size());
    }
    const std::string groupsLine = "groups count=" + std::to_string(groups.size()) +
                                   " largest=" + std::to_string(largest) + "\n";
    CommandResult counted = run(session, {"groups"});
    EXPECT_EQ(counted.code, 0) << counted.err;
    EXPECT_EQ(counted.out, groupsLine);
    std::string listedGroups = groupsLine;
    for (const auto& group : groups) {
        listedGroups +=
            "group size=" + std::to_string(group.size()) + " ids=" + idList(group) + "\n";
    }
    CommandResult listed = run(session, {"groups", "--list"});
    EXPECT_EQ(listed.code, 0) << listed.err;
    EXPECT_EQ(listed.out, listedGroups);

    CommandResult stats = run(session, {"stats"});
    EXPECT_EQ(stats.code, 0) << stats.err;
    const std::vector<std::string> statLines = linesOf(stats.out);
    ASSERT_EQ(statLines.size(), 2u) << stats.out;
    const std::uint64_t dataPages = fs::file_size(store.path()) / graphstore::storage::kPageSize;
    const std::uint64_t indexPages =
        fs::file_size(store.path() + ".idx") / graphstore::storage::kPageSize;
    EXPECT_EQ(statLines[0], "stats users=9 friend_records=14 data_pages=" +
                                std::to_string(dataPages) +
                                " index_pages=" + std::to_string(indexPages));
    std::string openLine = statLines[1];
    for (const char* key : {"open_us", "records_replayed", "images_applied", "pages_repaired",
                            "torn_bytes_cut", "index_rebuilt"}) {
        openLine = maskNumber(openLine, key);
    }
    EXPECT_EQ(openLine,
              "open open_us=T records_replayed=T images_applied=T pages_repaired=T "
              "torn_bytes_cut=T index_rebuilt=T");

    CommandResult verified = run(session, {"verify"});
    EXPECT_EQ(verified.code, 0) << verified.err;
    EXPECT_EQ(verified.out, "verify index=ok\n");

    CommandResult checkpointed = run(session, {"checkpoint"});
    EXPECT_EQ(checkpointed.code, 0) << checkpointed.err;
    EXPECT_EQ(checkpointed.out, "checkpoint ok\n");

    // generate with seed 7: the rows prepareStore builds from the same seed.
    const std::string generated = (dir.path() / "seed7_users.txt").string();
    std::ostringstream genOut;
    std::ostringstream genErr;
    EXPECT_EQ(generateUsersFile(generated, 25, 40, 7, genOut, genErr), 0) << genErr.str();
    EXPECT_EQ(genOut.str(),
              "generated file=" + generated + " users=25 friendships=40 friend_records=80 seed=7\n");
    std::mt19937_64 rng(7);
    std::vector<graphstore::storage::UserRow> rows = graphstore::benchdata::makeUsers(rng, 25);
    for (const auto& [a, b] : graphstore::benchdata::randomPairs(rng, 25, 40)) {
        rows[a].friends.push_back(b);
        rows[b].friends.push_back(a);
    }
    Network written;
    std::ostringstream diag;
    ASSERT_EQ(written.readUsers(generated.c_str(), diag), 0) << diag.str();
    ASSERT_EQ(written.numUsers(), 25u);
    for (std::size_t id = 0; id < 25; ++id) {
        User* user = written.getUser(id);
        EXPECT_EQ(user->getName(), rows[id].name) << id;
        EXPECT_EQ(user->getYear(), rows[id].birthYear) << id;
        EXPECT_EQ(user->getZip(), rows[id].zip) << id;
        const std::vector<std::size_t> expected(rows[id].friends.begin(), rows[id].friends.end());
        EXPECT_EQ(user->getFriends(), expected) << id;
    }
}

// M-001-S2-nqlr normal: a shell session answers add-user, add-friend and path
// lines in order, stops at quit, and the added user and friendship are in the
// store.
TEST(CliCommands, M_001_S2_sxcl_shellAnswersAndMutationLines) {
    ScratchDir dir;
    OpenStore store(dir.path());
    ASSERT_TRUE(store.ok());
    Session session = store.session();
    ASSERT_EQ(run(session, {"load", dataFile("small_users.txt")}).code, 0);

    std::istringstream in(
        "add-user Zed  Quill 1990 90210\n"
        "add-friend 9 8\n"
        "path 9 8\n"
        "remove-friend 9 8\n"
        "add-friend 9 8\n"
        "quit\n"
        "path 0 1\n");
    std::ostringstream out;
    std::ostringstream err;
    EXPECT_EQ(runShell(session, in, out, err, false), 0) << err.str();
    EXPECT_EQ(out.str(),
              "added user id=9\n"
              "added friendship a=9 b=8\n"
              "path from=9 to=8 hops=1 ids=9,8\n"
              "removed friendship a=9 b=8\n"
              "added friendship a=9 b=8\n");
    EXPECT_EQ(err.str(), "");
    ASSERT_EQ(store.net().numUsers(), 10u);
    auto found = store.net().findUser(9);
    ASSERT_TRUE(found.ok()) << found.status().message();
    ASSERT_TRUE(found.value().has_value());
    EXPECT_EQ(found.value()->name, "Zed Quill");
    EXPECT_EQ(found.value()->birthYear, 1990u);
    EXPECT_EQ(found.value()->zip, 90210u);
    auto friends = store.net().friendsOf(9);
    ASSERT_TRUE(friends.ok());
    EXPECT_EQ(friends.value(), (std::vector<std::uint64_t>{8}));
}

// M-001-S3-nqlr edge: runShell skips blank and # lines, prefixes each error
// line with 'error <command>: ', answers every later line and returns 1 at end
// of input and at quit once a command failed; the prompt is printed only when
// asked for.
TEST(CliCommands, M_001_S3_sxcl_shellSkipsCommentsAndKeepsGoing) {
    ScratchDir dir;
    OpenStore store(dir.path());
    ASSERT_TRUE(store.ok());
    Session session = store.session();
    ASSERT_EQ(run(session, {"load", dataFile("small_users.txt")}).code, 0);

    std::istringstream in(
        "\n"
        "# a comment line\n"
        "   \t  \n"
        "  #indented comment\n"
        "path 0 5\n"
        "frobnicate 1 2\n"
        "path 0 x\n"
        "add-user Yan Ott 2000 12345\n"
        "path\t0   1\n");
    std::ostringstream out;
    std::ostringstream err;
    EXPECT_EQ(runShell(session, in, out, err, false), 1);
    EXPECT_EQ(out.str(),
              "path from=0 to=5 hops=3 ids=0,2,4,5\n"
              "added user id=9\n"
              "path from=0 to=1 hops=1 ids=0,1\n");
    const std::vector<std::string> errLines = linesOf(err.str());
    ASSERT_GE(errLines.size(), 2u) << err.str();
    bool sawUnknown = false;
    bool sawPath = false;
    for (const std::string& line : errLines) {
        EXPECT_EQ(line.rfind("error ", 0), 0u) << line;
        sawUnknown = sawUnknown || line.rfind("error frobnicate: ", 0) == 0;
        sawPath = sawPath || line.rfind("error path: ", 0) == 0;
    }
    EXPECT_TRUE(sawUnknown) << err.str();
    EXPECT_TRUE(sawPath) << err.str();
    EXPECT_EQ(store.net().numUsers(), 10u);

    std::istringstream failedThenQuit("path 0 99\nquit\n");
    std::ostringstream out2;
    std::ostringstream err2;
    EXPECT_EQ(runShell(session, failedThenQuit, out2, err2, false), 1);
    EXPECT_EQ(out2.str(), "");
    EXPECT_NE(err2.str().find("error path: unknown user 99"), std::string::npos) << err2.str();

    std::istringstream clean("path 6 7\nexit\n");
    std::ostringstream out3;
    std::ostringstream err3;
    EXPECT_EQ(runShell(session, clean, out3, err3, false), 0) << err3.str();
    EXPECT_EQ(out3.str(), "path from=6 to=7 hops=1 ids=6,7\n");

    std::istringstream prompted("path 6 7\nquit\n");
    std::ostringstream out4;
    std::ostringstream err4;
    EXPECT_EQ(runShell(session, prompted, out4, err4, true), 0) << err4.str();
    EXPECT_NE(out4.str().find("graphstore> "), std::string::npos) << out4.str();
    EXPECT_NE(out4.str().find("path from=6 to=7 hops=1 ids=6,7\n"), std::string::npos);
}

// M-001-S5-nqlr edge: load on a store holding users without --replace returns
// 2 naming the store and its user count and keeps the users; load --replace
// replaces them; generate refuses an existing file and out-of-range counts
// with 2 and writes no file.
TEST(CliCommands, M_001_S5_sxcl_loadRefusalReplaceAndGenerateBounds) {
    ScratchDir dir;
    OpenStore store(dir.path());
    ASSERT_TRUE(store.ok());
    Session session = store.session();
    ASSERT_EQ(run(session, {"load", dataFile("small_users.txt")}).code, 0);
    ASSERT_EQ(store.net().numUsers(), 9u);

    CommandResult refused = run(session, {"load", dataFile("small_users.txt")});
    EXPECT_EQ(refused.code, 2);
    EXPECT_EQ(refused.out, "");
    EXPECT_NE(refused.err.find(store.path()), std::string::npos) << refused.err;
    EXPECT_NE(refused.err.find("9 users"), std::string::npos) << refused.err;
    EXPECT_EQ(store.net().numUsers(), 9u);

    const std::string five = (dir.path() / "five.txt").string();
    std::ostringstream out;
    std::ostringstream err;
    ASSERT_EQ(generateUsersFile(five, 5, 4, 3, out, err), 0) << err.str();
    CommandResult replaced = run(session, {"load", five, "--replace"});
    EXPECT_EQ(replaced.code, 0) << replaced.err;
    EXPECT_EQ(maskNumber(maskNumber(replaced.out, "read_us"), "store_us"),
              "load file=" + five + " users=5 friendships=4 friend_records=8 read_us=T store_us=T\n");
    EXPECT_EQ(store.net().numUsers(), 5u);

    const std::string before = readFileBytes(five);
    std::ostringstream existsOut;
    std::ostringstream existsErr;
    EXPECT_EQ(generateUsersFile(five, 7, 3, 9, existsOut, existsErr), 2);
    EXPECT_NE(existsErr.str().find(five), std::string::npos) << existsErr.str();
    EXPECT_EQ(readFileBytes(five), before);

    const std::string zero = (dir.path() / "zero.txt").string();
    std::ostringstream zeroOut;
    std::ostringstream zeroErr;
    EXPECT_EQ(generateUsersFile(zero, 0, 0, 1, zeroOut, zeroErr), 2);
    EXPECT_NE(zeroErr.str().find("--users"), std::string::npos) << zeroErr.str();
    EXPECT_FALSE(fs::exists(zero));

    const std::string over = (dir.path() / "over.txt").string();
    std::ostringstream overOut;
    std::ostringstream overErr;
    EXPECT_EQ(generateUsersFile(over, 4, 7, 1, overOut, overErr), 2);
    EXPECT_NE(overErr.str().find("--friendships"), std::string::npos) << overErr.str();
    EXPECT_FALSE(fs::exists(over));

    // Every pair of 4 users (4*3/2 = 6) is inside the bound.
    const std::string full = (dir.path() / "full.txt").string();
    std::ostringstream fullOut;
    std::ostringstream fullErr;
    EXPECT_EQ(generateUsersFile(full, 4, 6, 1, fullOut, fullErr), 0) << fullErr.str();
    EXPECT_EQ(fullOut.str(),
              "generated file=" + full + " users=4 friendships=6 friend_records=12 seed=1\n");
    EXPECT_TRUE(fs::exists(full));
}

// M-001-S6-nqlr error: bad arguments return 2 with a usage or unknown user
// line; friendship refusals by the store return 4 with the store's message;
// the store is unchanged and no added or removed line is printed.
TEST(CliCommands, M_001_S6_sxcl_badArgumentsAndStoreRefusals) {
    ScratchDir dir;
    OpenStore store(dir.path());
    ASSERT_TRUE(store.ok());
    Session session = store.session();
    ASSERT_EQ(run(session, {"load", dataFile("small_users.txt")}).code, 0);

    const std::vector<std::vector<std::string>> usageCases = {
        {"frobnicate"}, {"path", "0"},         {"path", "0", "x"},
        {"distance"},   {"add-friend", "0"},   {"add-user", "1990", "90210"},
        {"suggest", "-1"}, {"friends", "abc"}, {"add-user", "Zed", "x", "90210"},
    };
    for (const auto& words : usageCases) {
        CommandResult bad = run(session, words);
        EXPECT_EQ(bad.code, 2) << words[0];
        EXPECT_EQ(bad.out, "") << words[0];
        EXPECT_FALSE(bad.err.empty()) << words[0];
    }
    CommandResult unknownCommand = run(session, {"frobnicate"});
    EXPECT_NE(unknownCommand.err.find("usage"), std::string::npos) << unknownCommand.err;

    for (const auto& words : std::vector<std::vector<std::string>>{
             {"user", "9"}, {"path", "0", "9"}, {"add-friend", "9", "0"}, {"friends", "9"}}) {
        CommandResult unknown = run(session, words);
        EXPECT_EQ(unknown.code, 2) << words[0];
        EXPECT_EQ(unknown.out, "") << words[0];
        EXPECT_NE(unknown.err.find("unknown user 9"), std::string::npos) << unknown.err;
    }

    CommandResult self = run(session, {"add-friend", "0", "0"});
    EXPECT_EQ(self.code, 4);
    EXPECT_EQ(self.out, "");
    EXPECT_NE(self.err.find(store.path() + ": user 0 cannot befriend itself"), std::string::npos)
        << self.err;

    CommandResult duplicate = run(session, {"add-friend", "0", "1"});
    EXPECT_EQ(duplicate.code, 4);
    EXPECT_EQ(duplicate.out, "");
    EXPECT_NE(duplicate.err.find(store.path() + ": friendship 0-1 already exists"),
              std::string::npos)
        << duplicate.err;

    CommandResult missing = run(session, {"remove-friend", "0", "3"});
    EXPECT_EQ(missing.code, 4);
    EXPECT_EQ(missing.out, "");
    EXPECT_NE(missing.err.find(store.path() + ": friendship 0-3 does not exist"),
              std::string::npos)
        << missing.err;

    EXPECT_EQ(store.net().numUsers(), 9u);
    auto friendsOf0 = store.net().friendsOf(0);
    ASSERT_TRUE(friendsOf0.ok());
    std::vector<std::uint64_t> sorted0 = friendsOf0.value();
    std::sort(sorted0.begin(), sorted0.end());
    EXPECT_EQ(sorted0, (std::vector<std::uint64_t>{1, 2}));
    CommandResult stats = run(session, {"stats"});
    EXPECT_EQ(stats.out.rfind("stats users=9 friend_records=14 ", 0), 0u) << stats.out;
}

// M-001-S7-nqlr error: load of a users file readUsers rejects, or of a file
// that cannot be opened, returns 3 with every diag line and leaves the store
// as it was.
TEST(CliCommands, M_001_S7_sxcl_defectFilesReturn3WithDiagLines) {
    ScratchDir dir;
    OpenStore store(dir.path());
    ASSERT_TRUE(store.ok());
    Session session = store.session();
    ASSERT_EQ(run(session, {"load", dataFile("small_users.txt")}).code, 0);

    const std::string badId = dataFile("defects/bad_id_users.txt");
    CommandResult bad = run(session, {"load", badId, "--replace"});
    EXPECT_EQ(bad.code, 3);
    EXPECT_NE(bad.err.find(badId + ":12: user id 7 does not match position 2\n"), std::string::npos)
        << bad.err;
    EXPECT_EQ(store.net().numUsers(), 9u);

    const std::string dangling = dataFile("defects/dangling_friend_users.txt");
    Network oracle;
    std::ostringstream diag;
    ASSERT_EQ(oracle.readUsers(dangling.c_str(), diag), -1);
    const std::vector<std::string> diagLines = linesOf(diag.str());
    ASSERT_EQ(diagLines.size(), 1u);
    ASSERT_EQ(diagLines[0].rfind(dangling + ":6: unknown friend id", 0), 0u) << diagLines[0];
    CommandResult danglingRun = run(session, {"load", dangling, "--replace"});
    EXPECT_EQ(danglingRun.code, 3);
    for (const std::string& line : diagLines) {
        EXPECT_NE(danglingRun.err.find(line + "\n"), std::string::npos) << danglingRun.err;
    }
    EXPECT_EQ(store.net().numUsers(), 9u);

    const std::string absent = (dir.path() / "no_such_users.txt").string();
    CommandResult missing = run(session, {"load", absent, "--replace"});
    EXPECT_EQ(missing.code, 3);
    EXPECT_NE(missing.err.find(absent + ": cannot open file\n"), std::string::npos) << missing.err;
    EXPECT_EQ(store.net().numUsers(), 9u);
    CommandResult stats = run(session, {"stats"});
    EXPECT_EQ(stats.out.rfind("stats users=9 friend_records=14 ", 0), 0u) << stats.out;
}

}  // namespace
