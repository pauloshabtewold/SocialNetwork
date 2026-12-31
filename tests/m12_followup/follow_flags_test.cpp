#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "m12_support.h"
#include "protocol.h"
#include "replication.h"

// graphstore_server follower flags in the default build: the follow token is
// refused over plaintext, the follow security flags need --follow-host, and
// a follower that cannot reach its leader says why on stderr, once per cause
// and never with the token.
namespace {

using graphstore::test::m12::Child;
using graphstore::test::m12::contains;
using graphstore::test::m12::fileText;
using graphstore::test::m12::hasLineStarting;
using graphstore::test::m12::fs::path;
using graphstore::test::m12::randomToken;
using graphstore::test::m12::runToEnd;
using graphstore::test::m12::ScratchDir;
using graphstore::test::m12::spawnChild;
using graphstore::test::m12::stopChild;
using graphstore::test::m12::waitListening;
using graphstore::test::m12::writeTokenFile;

namespace server = graphstore::server;
using Clock = std::chrono::steady_clock;

constexpr const char* kServer = GRAPHSTORE_M12_SERVER;
constexpr const char* kCli = GRAPHSTORE_M12_CLI;
constexpr const char* kCause = "cannot connect to the leader";

// post: how many times part occurs in text
std::size_t countOf(const std::string& text, const std::string& part) {
    std::size_t count = 0;
    for (std::size_t at = text.find(part); at != std::string::npos;
         at = text.find(part, at + part.size())) {
        ++count;
    }
    return count;
}

// post: a loopback port nothing listens on: bound, read back and closed
std::uint16_t closedPort() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return 0;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof addr;
    std::uint16_t port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 &&
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &size) == 0) {
        port = ntohs(addr.sin_port);
    }
    ::close(fd);
    return port;
}

class FollowFlags : public ::testing::Test {
protected:
    void SetUp() override {
        token_ = randomToken(32);
        ASSERT_TRUE(writeTokenFile(at("follow.token"), token_, 0600));
    }

    void TearDown() override {
        for (Child& child : children_) {
            stopChild(child);
        }
    }

    path at(const std::string& name) const { return dir_.path() / name; }

    std::string makeStore(const std::string& name) {
        const std::string store = at(name).string();
        const int loaded = runToEnd(
            {kCli, "load", store, std::string(GRAPHSTORE_TEST_DATA_DIR) + "/small_users.txt"},
            at(name + ".load.out"), at(name + ".load.err"));
        EXPECT_EQ(loaded, 0) << fileText(at(name + ".load.err"));
        return store;
    }

    // post: the server child named name running argv after the binary, and
    //       its port once it listens
    std::optional<std::uint16_t> startServer(const std::string& name,
                                             const std::vector<std::string>& args) {
        std::vector<std::string> argv = {kServer};
        argv.insert(argv.end(), args.begin(), args.end());
        children_.push_back(spawnChild(argv, at(name + ".out"), at(name + ".err")));
        Child& child = children_.back();
        if (child.pid < 0) {
            ADD_FAILURE() << "spawn graphstore_server failed";
            return std::nullopt;
        }
        int exitCode = -1;
        std::optional<std::uint16_t> port = waitListening(child, exitCode);
        if (!port) {
            ADD_FAILURE() << name << ": no listening line (exit " << exitCode
                          << "): " << fileText(at(name + ".err"));
        }
        return port;
    }

    // post: whether the stderr of name holds part within limit
    bool waitForStderr(const std::string& name, const std::string& part,
                       std::chrono::milliseconds limit) {
        const auto deadline = Clock::now() + limit;
        while (Clock::now() < deadline) {
            if (contains(fileText(at(name + ".err")), part)) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return false;
    }

    ScratchDir dir_;
    std::string token_;
    std::vector<Child> children_;
};

// --follow-token-file without --follow-tls-ca or --allow-plaintext-auth exits
// 2 with the plaintext refusal, before any socket exists, and never prints
// the token.
TEST_F(FollowFlags, FollowTokenOverPlaintextIsRefused) {
    const std::string store = makeStore("store.gsdb");
    const int rc = runToEnd({kServer, store, "--port", "0", "--follow-host", "127.0.0.1",
                             "--follow-port", "1", "--follow-token-file",
                             at("follow.token").string()},
                            at("refused.out"), at("refused.err"));
    const std::string out = fileText(at("refused.out"));
    const std::string err = fileText(at("refused.err"));
    EXPECT_EQ(rc, 2) << err;
    EXPECT_TRUE(contains(err, "graphstore_server: refused: --follow-token-file sends the token in"
                              " plaintext"))
        << err;
    EXPECT_FALSE(hasLineStarting(err, "usage:")) << err;
    EXPECT_FALSE(hasLineStarting(out, "listening ")) << out;
    EXPECT_FALSE(contains(out + err, token_));
}

// --follow-token-file and --follow-tls-ca each need --follow-host: without
// it the server exits 2 with the usage line and does not listen.
TEST_F(FollowFlags, FollowSecurityFlagsNeedFollowHost) {
    const std::string store = makeStore("store.gsdb");
    for (const char* flag : {"--follow-token-file", "--follow-tls-ca"}) {
        const std::string name = std::string("usage") + flag;
        const int rc = runToEnd({kServer, store, "--port", "0", flag, at("follow.token").string()},
                                at(name + ".out"), at(name + ".err"));
        const std::string out = fileText(at(name + ".out"));
        const std::string err = fileText(at(name + ".err"));
        EXPECT_EQ(rc, 2) << flag << ": " << err;
        EXPECT_TRUE(hasLineStarting(err, "usage: graphstore_server")) << flag << ": " << err;
        EXPECT_FALSE(hasLineStarting(out, "listening ")) << flag << ": " << out;
        EXPECT_FALSE(contains(out + err, token_)) << flag;
    }
}

// A follower whose leader is down names the connect failure on stderr once,
// not once per kReplReconnectMs retry.
TEST_F(FollowFlags, FollowerNamesUnreachableLeaderOnce) {
    const std::string store = makeStore("follower.gsdb");
    const std::uint16_t down = closedPort();
    ASSERT_NE(down, 0);
    ASSERT_TRUE(startServer("follower", {store, "--port", "0", "--follow-host", "127.0.0.1",
                                         "--follow-port", std::to_string(down)})
                    .has_value());
    ASSERT_TRUE(waitForStderr("follower", kCause, std::chrono::seconds(10)))
        << fileText(at("follower.err"));
    // Three more retries at least.
    std::this_thread::sleep_for(std::chrono::milliseconds(3 * server::kReplReconnectMs + 500));
    const std::string err = fileText(at("follower.err"));
    EXPECT_EQ(countOf(err, kCause), 1u) << err;
    EXPECT_TRUE(contains(err, "127.0.0.1:" + std::to_string(down) + ": connect:")) << err;
}

// A follower whose token the leader refuses names the refusal on stderr once
// and never writes the token it sent.
TEST_F(FollowFlags, FollowerNamesRefusedTokenWithoutTheToken) {
    const std::string leaderToken = randomToken(32);
    ASSERT_TRUE(writeTokenFile(at("leader.token"), leaderToken, 0600));
    const std::string leaderStore = makeStore("leader.gsdb");
    const std::string followerStore = makeStore("follower.gsdb");
    const std::optional<std::uint16_t> leader =
        startServer("leader", {leaderStore, "--port", "0", "--leader", "--token-file",
                               at("leader.token").string(), "--allow-plaintext-auth"});
    ASSERT_TRUE(leader.has_value());
    ASSERT_TRUE(startServer("follower",
                            {followerStore, "--port", "0", "--follow-host", "127.0.0.1",
                             "--follow-port", std::to_string(*leader), "--follow-token-file",
                             at("follow.token").string(), "--allow-plaintext-auth"})
                    .has_value());
    ASSERT_TRUE(waitForStderr("follower", "auth: refused", std::chrono::seconds(10)))
        << fileText(at("follower.err"));
    std::this_thread::sleep_for(std::chrono::milliseconds(3 * server::kReplReconnectMs + 500));
    const std::string err = fileText(at("follower.err"));
    EXPECT_EQ(countOf(err, kCause), 1u) << err;
    for (const char* name : {"follower.out", "follower.err", "leader.out", "leader.err"}) {
        const std::string text = fileText(at(name));
        EXPECT_FALSE(contains(text, token_)) << name << " holds the follower token";
        EXPECT_FALSE(contains(text, leaderToken)) << name << " holds the leader token";
    }
}

}  // namespace
