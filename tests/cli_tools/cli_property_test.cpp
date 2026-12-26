#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "commands.h"
#include "db/durable_network.h"
#include "network.h"
#include "user.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::cli::runCommand;
using graphstore::cli::Session;
using graphstore::cli::splitWords;

namespace fs = std::filesystem;

class PropertyDir {
public:
    explicit PropertyDir(std::uint64_t seed) {
        std::random_device device;
        path_ = fs::temp_directory_path() /
                ("graphstore_cli_property_" + std::to_string(seed) + "_" +
                 std::to_string((static_cast<std::uint64_t>(device()) << 32) ^ device()));
        fs::create_directories(path_);
    }
    ~PropertyDir() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    PropertyDir(const PropertyDir&) = delete;
    PropertyDir& operator=(const PropertyDir&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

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

std::string answer(Session& session, const std::vector<std::string>& words, int& code) {
    std::ostringstream out;
    std::ostringstream err;
    code = runCommand(session, words, out, err);
    return out.str();
}

// Writes a users file of `users` users and a random set of undirected
// friendships drawn from rng, through Network::writeUsers.
void writeRandomUsers(const std::string& file, std::mt19937_64& rng, std::size_t users) {
    std::vector<std::vector<std::size_t>> friends(users);
    const std::uint64_t density = rng() % 4;
    for (std::size_t a = 0; a < users; ++a) {
        for (std::size_t b = a + 1; b < users; ++b) {
            if (rng() % 8 <= density) {
                friends[a].push_back(b);
                friends[b].push_back(a);
            }
        }
    }
    Network network;
    for (std::size_t id = 0; id < users; ++id) {
        ASSERT_EQ(network.addUser(std::make_unique<User>(
                      id, "prop user " + std::to_string(id), 1950 + rng() % 60,
                      10000 + rng() % 90000, friends[id])),
                  0);
    }
    ASSERT_EQ(network.writeUsers(file.c_str()), 0);
}

// M-001-S8-nqlr edge (property): for seeds 1 to 20 (design default PD-019,
// the 20 seeds of tests/graph/graph_property_test.cpp) random graphs of 2 to
// 40 users loaded through runCommand load give path, groups --list, suggest
// and distance answers equal to the Network answers on the same file, and
// splitWords returns the words of any line joined by random runs of spaces and
// tabs.
TEST(CliProperty, M_001_S8_sxcl) {
    for (std::uint64_t seed = 1; seed <= 20; ++seed) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        std::mt19937_64 rng(seed);
        const std::size_t users = 2 + rng() % 39;
        PropertyDir dir(seed);
        const std::string file = (dir.path() / "users.txt").string();
        writeRandomUsers(file, rng, users);

        Network oracle;
        std::ostringstream diag;
        ASSERT_EQ(oracle.readUsers(file.c_str(), diag), 0) << diag.str();
        ASSERT_EQ(oracle.numUsers(), users);

        const std::string storePath = (dir.path() / "store.gsdb").string();
        auto opened = DurableNetwork::open(storePath);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        std::unique_ptr<DurableNetwork> net = std::move(opened).value();
        Session session{storePath, *net, 0};

        int code = -1;
        const std::string loaded = answer(session, {"load", file}, code);
        EXPECT_EQ(code, 0);
        EXPECT_EQ(loaded.rfind("load file=" + file + " users=" + std::to_string(users) + " ", 0),
                  0u)
            << loaded;
        ASSERT_EQ(net->numUsers(), users);

        for (int i = 0; i < 60; ++i) {
            const std::size_t from = rng() % users;
            const std::size_t to = rng() % users;
            const std::vector<std::size_t> ids = oracle.shortestPath(from, to);
            const std::string hops = ids.empty() ? "none" : std::to_string(ids.size() - 1);
            EXPECT_EQ(answer(session, {"path", std::to_string(from), std::to_string(to)}, code),
                      "path from=" + std::to_string(from) + " to=" + std::to_string(to) +
                          " hops=" + hops + " ids=" + idList(ids) + "\n");
            EXPECT_EQ(code, 0);

            const std::size_t distance = 1 + rng() % 4;
            std::size_t found = 0;
            const std::vector<std::size_t> distIds = oracle.distanceUser(from, found, distance);
            const std::string foundText =
                found == static_cast<std::size_t>(-1) ? "none" : std::to_string(found);
            EXPECT_EQ(
                answer(session, {"distance", std::to_string(from), std::to_string(distance)}, code),
                "distance from=" + std::to_string(from) + " distance=" + std::to_string(distance) +
                    " to=" + foundText + " ids=" + idList(distIds) + "\n");
            EXPECT_EQ(code, 0);
        }

        for (std::size_t who = 0; who < users; ++who) {
            std::size_t score = 0;
            const std::vector<std::size_t> suggested = oracle.suggestFriends(who, score);
            EXPECT_EQ(answer(session, {"suggest", std::to_string(who)}, code),
                      "suggest who=" + std::to_string(who) + " score=" + std::to_string(score) +
                          " ids=" + idList(suggested) + "\n");
            EXPECT_EQ(code, 0);
        }

        const std::vector<std::vector<std::size_t>> groups = oracle.groups();
        std::size_t largest = 0;
        for (const auto& group : groups) {
            largest = std::max(largest, group.size());
        }
        std::string expectedGroups = "groups count=" + std::to_string(groups.size()) +
                                     " largest=" + std::to_string(largest) + "\n";
        for (const auto& group : groups) {
            expectedGroups +=
                "group size=" + std::to_string(group.size()) + " ids=" + idList(group) + "\n";
        }
        EXPECT_EQ(answer(session, {"groups", "--list"}, code), expectedGroups);
        EXPECT_EQ(code, 0);

        EXPECT_TRUE(net->close().ok());

        // splitWords round trip: random words joined by random runs of spaces
        // and tabs, with optional runs before the first and after the last.
        const std::string alphabet = "abcxyz019#-_.,/=";
        for (int trial = 0; trial < 50; ++trial) {
            std::vector<std::string> words(rng() % 7);
            for (std::string& word : words) {
                const std::size_t length = 1 + rng() % 6;
                for (std::size_t c = 0; c < length; ++c) {
                    word += alphabet[rng() % alphabet.size()];
                }
            }
            auto run = [&rng]() {
                std::string blanks(1 + rng() % 4, ' ');
                for (char& c : blanks) {
                    c = rng() % 2 == 0 ? ' ' : '\t';
                }
                return blanks;
            };
            std::string line = rng() % 2 == 0 ? run() : "";
            for (std::size_t w = 0; w < words.size(); ++w) {
                line += (w == 0 ? "" : run()) + words[w];
            }
            if (rng() % 2 == 0) {
                line += run();
            }
            EXPECT_EQ(splitWords(line), words) << "line '" << line << "'";
        }
    }
}

}  // namespace
