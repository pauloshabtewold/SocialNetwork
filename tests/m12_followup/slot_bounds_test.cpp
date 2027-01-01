#include <gtest/gtest.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include "m12_support.h"
#include "protocol.h"

// graphstore_server slot bounds in the default build: a tokenless peer that
// trickles the magic and an auth frame is closed one idle timeout after
// accept, a client that stops reading its responses loses its slot one idle
// timeout after its last byte and does not hold SIGTERM, graphstore_client
// gives up on a peer that never greets, and --max-connections is capped.
namespace {

using graphstore::test::m12::Child;
using graphstore::test::m12::contains;
using graphstore::test::m12::field;
using graphstore::test::m12::fileText;
using graphstore::test::m12::hasLineStarting;
using graphstore::test::m12::lines;
using graphstore::test::m12::fs::path;
using graphstore::test::m12::randomToken;
using graphstore::test::m12::rawConnect;
using graphstore::test::m12::rawFrame;
using graphstore::test::m12::runToEnd;
using graphstore::test::m12::ScratchDir;
using graphstore::test::m12::spawnChild;
using graphstore::test::m12::stopChild;
using graphstore::test::m12::waitExit;
using graphstore::test::m12::waitListening;
using graphstore::test::m12::writeTokenFile;

namespace server = graphstore::server;
using Clock = std::chrono::steady_clock;

constexpr const char* kServer = GRAPHSTORE_M12_SERVER;
constexpr const char* kClient = GRAPHSTORE_M12_CLIENT;
constexpr const char* kCli = GRAPHSTORE_M12_CLI;

#if defined(MSG_NOSIGNAL)
constexpr int kNoSignal = MSG_NOSIGNAL;
#else
constexpr int kNoSignal = 0;
#endif

long long msSince(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

// post: a loopback socket connected to port that has sent nothing, with
//       SO_NOSIGPIPE where the OS has it and receiveBuffer bytes of receive
//       buffer when not 0; -1 on failure
int plainConnect(std::uint16_t port, int receiveBuffer = 0) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
#if defined(SO_NOSIGPIPE)
    const int on = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    if (receiveBuffer > 0) {
        ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &receiveBuffer, sizeof receiveBuffer);
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

// post: a greeted plaintext connection, retried while the server answers
//       busy, within limitMs; -1 otherwise
int greetedWithin(std::uint16_t port, int limitMs) {
    const auto start = Clock::now();
    while (msSince(start) < limitMs) {
        const int fd = rawConnect(port);
        if (fd < 0) {
            return -1;
        }
        server::IoResult io = server::IoResult::Ok;
        const std::optional<server::Response> frame = rawFrame(fd, io, 5000);
        if (frame && frame->code == 0) {
            return fd;
        }
        ::close(fd);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return -1;
}

// Responses to this many pipelined 'stats' requests, each about a hundred
// bytes, far exceed a 4 KiB receive buffer plus the server's send buffer,
// while the requests themselves, 9 bytes each, fit the socket buffers.
constexpr int kPipelined = 6000;

// post: fd past the greeting and then sent kPipelined 'stats' requests
//       without reading any response, so the server's sends to fd stall.
//       False when the greeting did not arrive or the requests could not all
//       be sent within 5 s
bool stallReader(int fd) {
    if (::send(fd, "GSP1", 4, kNoSignal) != 4) {
        return false;
    }
    server::IoResult io = server::IoResult::Ok;
    const std::optional<server::Response> greeting = rawFrame(fd, io, 5000);
    if (!greeting || greeting->code != 0) {
        return false;
    }
    std::string requests;
    for (int i = 0; i < kPipelined; ++i) {
        requests += server::encodeRequest("stats");
    }
    const auto start = Clock::now();
    std::size_t at = 0;
    while (at < requests.size() && msSince(start) < 5000) {
        const ssize_t n =
            ::send(fd, requests.data() + at, requests.size() - at, MSG_DONTWAIT | kNoSignal);
        if (n > 0) {
            at += static_cast<std::size_t>(n);
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            return false;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    return at == requests.size();
}

class SlotBounds : public ::testing::Test {
protected:
    void SetUp() override {
        store_ = at("store.gsdb").string();
        const int loaded = runToEnd(
            {kCli, "load", store_, std::string(GRAPHSTORE_TEST_DATA_DIR) + "/small_users.txt"},
            at("load.out"), at("load.err"));
        ASSERT_EQ(loaded, 0) << fileText(at("load.err"));
    }

    void TearDown() override {
        for (Child& child : children_) {
            stopChild(child);
        }
    }

    path at(const std::string& name) const { return dir_.path() / name; }

    // post: a server on the store with extra flags, listening; its port
    std::optional<std::uint16_t> startServer(const std::vector<std::string>& extra) {
        std::vector<std::string> argv = {kServer, store_, "--port", "0"};
        argv.insert(argv.end(), extra.begin(), extra.end());
        children_.push_back(spawnChild(argv, at("server.out"), at("server.err")));
        Child& child = children_.back();
        if (child.pid < 0) {
            ADD_FAILURE() << "spawn graphstore_server failed";
            return std::nullopt;
        }
        int exitCode = -1;
        std::optional<std::uint16_t> port = waitListening(child, exitCode);
        if (!port) {
            ADD_FAILURE() << "no listening line (exit " << exitCode << ")";
        }
        return port;
    }

    ScratchDir dir_;
    std::string store_;
    std::vector<Child> children_;
};

// T1: with a token and --idle-timeout 2, a peer that sends the magic and
// then an auth frame one byte every 500 ms, so no single wait reaches the
// idle timeout, is still closed about 2 s after accept, not when it stops
// sending.
TEST_F(SlotBounds, PreAuthTricklerClosedWithinOneIdleTimeout) {
    ASSERT_TRUE(writeTokenFile(at("server.token"), randomToken(32), 0600));
    const std::optional<std::uint16_t> port =
        startServer({"--idle-timeout", "2", "--token-file", at("server.token").string(),
                     "--allow-plaintext-auth"});
    ASSERT_TRUE(port.has_value());
    const int fd = plainConnect(*port);
    ASSERT_GE(fd, 0);
    const std::string bytes = "GSP1" + server::encodeRequest("auth " + std::string(200, 'x'));
    const auto start = Clock::now();
    std::optional<long long> closedMs;
    std::array<char, 256> sink{};
    for (std::size_t i = 0; i < bytes.size() && msSince(start) < 10000 && !closedMs; ++i) {
        if (::send(fd, bytes.data() + i, 1, kNoSignal) != 1) {
            closedMs = msSince(start);
            break;
        }
        const auto sent = Clock::now();
        while (msSince(sent) < 500) {
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, static_cast<int>(500 - msSince(sent))) <= 0) {
                continue;
            }
            // The greeting is read and dropped; end of stream or a reset is
            // the close.
            if (::recv(fd, sink.data(), sink.size(), 0) <= 0) {
                closedMs = msSince(start);
                break;
            }
        }
    }
    ::close(fd);
    ASSERT_TRUE(closedMs.has_value()) << "a trickling peer was still open after 10 s";
    EXPECT_LT(*closedMs, 3500) << "a trickling peer held its slot for " << *closedMs << " ms";
    EXPECT_GE(*closedMs, 1500) << "closed before the idle timeout: " << *closedMs << " ms";
}

// T2: with --idle-timeout 2 and --max-connections 1, a client that stops
// reading its responses loses the only slot within one idle timeout of its
// last byte taken, so the next client is greeted.
TEST_F(SlotBounds, StalledReaderLosesItsSlot) {
    const std::optional<std::uint16_t> port =
        startServer({"--idle-timeout", "2", "--max-connections", "1"});
    ASSERT_TRUE(port.has_value());
    const int stalled = plainConnect(*port, 4096);
    ASSERT_GE(stalled, 0);
    ASSERT_TRUE(stallReader(stalled)) << "the pipelined requests were not all sent";
    const auto stalledAt = Clock::now();
    // The stalled connection still holds the only slot.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int probe = rawConnect(*port);
    ASSERT_GE(probe, 0);
    server::IoResult io = server::IoResult::Ok;
    const std::optional<server::Response> busy = rawFrame(probe, io, 5000);
    ::close(probe);
    ASSERT_TRUE(busy.has_value());
    EXPECT_EQ(busy->code, server::kExitBusy) << busy->err;
    const int next = greetedWithin(*port, 10000);
    const long long freedMs = msSince(stalledAt);
    ::close(stalled);
    ASSERT_GE(next, 0) << "no greeting within 10 s of the stall";
    ::close(next);
    EXPECT_LT(freedMs, 5000) << "the stalled slot was freed after " << freedMs << " ms";
}

// T2: SIGTERM stops a server whose only connection is a stalled reader
// within one idle timeout, with the usual exit code 0.
TEST_F(SlotBounds, StalledReaderDoesNotHoldSigterm) {
    const std::optional<std::uint16_t> port = startServer({"--idle-timeout", "2"});
    ASSERT_TRUE(port.has_value());
    const int stalled = plainConnect(*port, 4096);
    ASSERT_GE(stalled, 0);
    ASSERT_TRUE(stallReader(stalled)) << "the pipelined requests were not all sent";
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    Child& child = children_.back();
    const auto signalled = Clock::now();
    ASSERT_EQ(::kill(child.pid, SIGTERM), 0);
    const int rc = waitExit(child, std::chrono::seconds(10));
    const long long stopMs = msSince(signalled);
    ::close(stalled);
    EXPECT_EQ(rc, 0) << fileText(at("server.err"));
    EXPECT_LT(stopMs, 5000) << "SIGTERM took " << stopMs << " ms";
    EXPECT_TRUE(hasLineStarting(fileText(at("server.out")), "stopped ")) << fileText(at("server.out"));
}

// T12: graphstore_client against a port whose kernel completes the connect
// but that never greets exits 6 after its 10 s open bound, naming the server.
TEST_F(SlotBounds, ClientGivesUpOnSilentPeer) {
    const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(listener, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof addr;
    ASSERT_EQ(::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
    ASSERT_EQ(::listen(listener, 4), 0);
    ASSERT_EQ(::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &size), 0);
    const std::string port = std::to_string(ntohs(addr.sin_port));
    const auto start = Clock::now();
    const int rc = runToEnd({kClient, "--port", port, "stats"}, at("client.out"), at("client.err"));
    const long long ms = msSince(start);
    ::close(listener);
    const std::string err = fileText(at("client.err"));
    EXPECT_EQ(rc, server::kExitProtocol) << err;
    EXPECT_TRUE(contains(err, "127.0.0.1:" + port)) << err;
    EXPECT_GE(ms, 9000) << err;
    EXPECT_LT(ms, 20000) << err;
}

// T13: --max-connections takes 1 to 4096; 4097 exits 2 with the usage line
// and does not listen.
TEST_F(SlotBounds, MaxConnectionsIsCapped) {
    const int rc = runToEnd({kServer, store_, "--port", "0", "--max-connections", "4097"},
                            at("cap.out"), at("cap.err"));
    const std::string err = fileText(at("cap.err"));
    EXPECT_EQ(rc, 2) << err;
    EXPECT_TRUE(hasLineStarting(err, "usage: graphstore_server")) << err;
    EXPECT_TRUE(contains(err, "N is 1 to 4096")) << err;
    EXPECT_FALSE(hasLineStarting(fileText(at("cap.out")), "listening ")) << fileText(at("cap.out"));

    const std::optional<std::uint16_t> port = startServer({"--max-connections", "4096"});
    ASSERT_TRUE(port.has_value());
    EXPECT_TRUE(contains(fileText(at("server.out")), "max_connections=4096"))
        << fileText(at("server.out"));
}

// T3: graphstore_client without --token-file against a token server stops at
// the auth=token greeting with exit 6 and 'the server needs a token', and
// sends no request, so the server never answers 'auth: refused' and a
// command that would write is never run.
TEST_F(SlotBounds, TokenlessClientStopsAtTokenGreeting) {
    const std::string token = randomToken(32);
    ASSERT_TRUE(writeTokenFile(at("server.token"), token, 0600));
    ASSERT_TRUE(writeTokenFile(at("client.token"), token, 0600));
    const std::optional<std::uint16_t> port =
        startServer({"--token-file", at("server.token").string(), "--allow-plaintext-auth"});
    ASSERT_TRUE(port.has_value());
    const std::string p = std::to_string(*port);
    // post: the 'stats users=' field read with the token; empty on failure
    auto users = [&](const std::string& name) {
        runToEnd({kClient, "--port", p, "--token-file", at("client.token").string(),
                  "--allow-plaintext-auth", "stats"},
                 at(name + ".out"), at(name + ".err"));
        for (const std::string& line : lines(fileText(at(name + ".out")))) {
            if (std::optional<std::string> value = field(line, "users")) {
                return *value;
            }
        }
        return std::string();
    };
    const std::string before = users("before");
    ASSERT_FALSE(before.empty()) << fileText(at("before.err"));
    const int rc = runToEnd({kClient, "--port", p, "add-user", "Ann", "Lee", "1990", "10001"},
                            at("client.out"), at("client.err"));
    const std::string err = fileText(at("client.err"));
    EXPECT_EQ(rc, server::kExitProtocol) << err;
    EXPECT_TRUE(contains(err, "127.0.0.1:" + p + ": the server needs a token (--token-file)"))
        << err;
    EXPECT_FALSE(contains(err, "auth: refused")) << err;
    // The add-user never reached the store.
    EXPECT_EQ(users("after"), before);
}

}  // namespace
