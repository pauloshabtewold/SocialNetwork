#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include "m12_support.h"
#include "protocol.h"
#include "tls_stream.h"

// TLS follow-ups (built only with -DGRAPHSTORE_TLS=ON): a silent peer holds
// a TLS server slot for at most one idle timeout, a TLS client at the
// connection cap exits with the busy code, and a TLS write to a peer that is
// gone raises no SIGPIPE.
namespace {

using graphstore::test::m12::Child;
using graphstore::test::m12::contains;
using graphstore::test::m12::fileText;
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
constexpr const char* kClient = GRAPHSTORE_M12_CLIENT;
constexpr const char* kCli = GRAPHSTORE_M12_CLI;
constexpr const char* kCerts = GRAPHSTORE_M12_CERTS;
constexpr const char* kSiblingCerts = GRAPHSTORE_M12_SIBLING_CERTS;

// post: a loopback TCP socket connected to port that has sent nothing; -1
//       on failure
int silentConnect(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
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

// post: the milliseconds until the server closed fd (recv returned 0 or an
//       error), or nothing when it stayed open for limitMs
std::optional<long long> msUntilClosed(int fd, int limitMs) {
    const auto start = Clock::now();
    std::array<char, 256> sink{};
    while (true) {
        const auto spent =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        if (spent >= limitMs) {
            return std::nullopt;
        }
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, static_cast<int>(limitMs - spent)) <= 0) {
            continue;
        }
        const ssize_t r = ::recv(fd, sink.data(), sink.size(), 0);
        if (r <= 0) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start)
                .count();
        }
    }
}

// A loopback listener on a kernel-chosen port whose one connection runs
// script on its own thread. When script returns true the connection is held
// open until the peer closes or the listener is destroyed; false means
// script closed it.
class FakeServer {
public:
    using Script = bool (*)(int fd);

    explicit FakeServer(Script script) {
        listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof addr;
        if (listener_ < 0 || ::bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 ||
            ::listen(listener_, 1) != 0 ||
            ::getsockname(listener_, reinterpret_cast<sockaddr*>(&addr), &size) != 0) {
            return;
        }
        port_ = ntohs(addr.sin_port);
        if (::pipe(stop_.data()) != 0) {
            port_ = 0;
            return;
        }
        thread_ = std::thread([this, script] {
            std::array<pollfd, 2> wait{};
            wait[0] = {listener_, POLLIN, 0};
            wait[1] = {stop_[0], POLLIN, 0};
            if (::poll(wait.data(), wait.size(), 90000) <= 0 || (wait[1].revents & POLLIN) != 0) {
                return;
            }
            const int fd = ::accept(listener_, nullptr, nullptr);
            if (fd < 0) {
                return;
            }
            if (!script(fd)) {
                return;
            }
            // Held until the peer closes or the test ends; bytes it sends
            // are dropped.
            std::array<pollfd, 2> hold{};
            hold[0] = {fd, POLLIN, 0};
            hold[1] = {stop_[0], POLLIN, 0};
            std::array<char, 4096> sink{};
            while (::poll(hold.data(), hold.size(), 90000) > 0 && (hold[1].revents & POLLIN) == 0) {
                if (::recv(fd, sink.data(), sink.size(), 0) <= 0) {
                    break;
                }
            }
            ::close(fd);
        });
    }

    FakeServer(const FakeServer&) = delete;
    FakeServer& operator=(const FakeServer&) = delete;

    ~FakeServer() {
        if (stop_[1] >= 0) {
            const char byte = 's';
            if (::write(stop_[1], &byte, 1) != 1) {
                ADD_FAILURE() << "cannot wake the fake server";
            }
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        for (const int fd : {listener_, stop_[0], stop_[1]}) {
            if (fd >= 0) {
                ::close(fd);
            }
        }
    }

    std::uint16_t port() const { return port_; }

private:
    int listener_ = -1;
    std::uint16_t port_ = 0;
    std::array<int, 2> stop_{-1, -1};
    std::thread thread_;
};

class TlsFollowup : public ::testing::Test {
protected:
    void SetUp() override {
        const int rc = runToEnd({kCerts, dir_.path().string()}, at("certs.out"), at("certs.err"));
        ASSERT_EQ(rc, 0) << "graphstore_make_test_certs: " << fileText(at("certs.err"));
        token_ = randomToken(32);
        ASSERT_TRUE(writeTokenFile(at("server.token"), token_, 0600));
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

    // post: a TLS server with the token and extra flags, listening; its port
    std::optional<std::uint16_t> startTlsServer(const std::vector<std::string>& extra) {
        return startTlsServerWith(at("server.pem"), at("server.key"), extra);
    }

    // post: a TLS server presenting cert and key with the token and extra
    //       flags, listening; its port
    std::optional<std::uint16_t> startTlsServerWith(const path& cert, const path& key,
                                                    const std::vector<std::string>& extra) {
        std::vector<std::string> argv = {kServer,      store_,
                                         "--port",     "0",
                                         "--token-file", at("server.token").string(),
                                         "--tls-cert", cert.string(),
                                         "--tls-key",  key.string()};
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
    std::string token_;
    std::string store_;
    std::vector<Child> children_;
};

// A peer that connects and sends nothing, and one that sends one byte of a
// TLS record header and then nothing, are each closed within one idle
// timeout (2 s here, with 1 s of slack), not after the plaintext check and
// then the handshake each waited one.
TEST_F(TlsFollowup, SilentPeerHeldAtMostOneIdleTimeout) {
    const std::optional<std::uint16_t> port = startTlsServer({"--idle-timeout", "2"});
    ASSERT_TRUE(port.has_value());

    const int silent = silentConnect(*port);
    ASSERT_GE(silent, 0);
    const std::optional<long long> silentMs = msUntilClosed(silent, 10000);
    ::close(silent);
    ASSERT_TRUE(silentMs.has_value()) << "a silent peer was still open after 10 s";
    EXPECT_LT(*silentMs, 3000) << "a silent peer held its slot for " << *silentMs << " ms";
    EXPECT_GE(*silentMs, 1500) << "closed before the idle timeout: " << *silentMs << " ms";

    const int partial = silentConnect(*port);
    ASSERT_GE(partial, 0);
    const char recordStart = 0x16;
    ASSERT_EQ(::send(partial, &recordStart, 1, 0), 1);
    const std::optional<long long> partialMs = msUntilClosed(partial, 10000);
    ::close(partial);
    ASSERT_TRUE(partialMs.has_value()) << "a stalled handshake was still open after 10 s";
    EXPECT_LT(*partialMs, 3000) << "a stalled handshake held its slot for " << *partialMs << " ms";
}

// T6: a certificate the client's CA signed for another address is refused:
// a client dialing 127.0.0.1 with that CA exits 6 against a server whose
// certificate names only 10.0.0.1, with the verify reason on stderr, while a
// sibling certificate naming 127.0.0.1 from the same CA is accepted. A CA
// that signed neither is refused with the same verify-failure text.
TEST_F(TlsFollowup, CertificateForAnotherAddressIsRefused) {
    const path sibling = at("sibling");
    ASSERT_TRUE(std::filesystem::create_directory(sibling));
    const int made = runToEnd({kSiblingCerts, sibling.string()}, at("sibling.out"),
                              at("sibling.err"));
    ASSERT_EQ(made, 0) << "graphstore_make_sibling_certs: " << fileText(at("sibling.err"));
    const auto ask = [&](std::uint16_t port, const path& ca, const std::string& name,
                         std::string& err) {
        const int rc = runToEnd({kClient, "--port", std::to_string(port), "--tls-ca", ca.string(),
                                 "--token-file", at("server.token").string(), "stats"},
                                at(name + ".out"), at(name + ".err"));
        err = fileText(at(name + ".err"));
        EXPECT_FALSE(contains(err + fileText(at(name + ".out")), token_)) << name;
        return rc;
    };
    std::string err;

    const std::optional<std::uint16_t> right =
        startTlsServerWith(sibling / "right-ip.pem", sibling / "right-ip.key", {});
    ASSERT_TRUE(right.has_value());
    EXPECT_EQ(ask(*right, sibling / "ca.pem", "right", err), 0) << err;
    stopChild(children_.back());

    const std::optional<std::uint16_t> wrong =
        startTlsServerWith(sibling / "wrong-ip.pem", sibling / "wrong-ip.key", {});
    ASSERT_TRUE(wrong.has_value());
    EXPECT_EQ(ask(*wrong, sibling / "ca.pem", "wrong", err), server::kExitProtocol) << err;
    EXPECT_TRUE(contains(err, "127.0.0.1:" + std::to_string(*wrong))) << err;
    EXPECT_TRUE(contains(err, "certificate verify failed")) << err;
    EXPECT_TRUE(contains(err, "IP address mismatch")) << err;

    EXPECT_EQ(ask(*wrong, at("other-ca.pem"), "otherCa", err), server::kExitProtocol) << err;
    EXPECT_TRUE(contains(err, "certificate verify failed")) << err;
}

// A TLS client that reaches a server at its connection cap gets the
// server's plaintext busy frame and exits 5 with the busy line, as a
// plaintext client does.
TEST_F(TlsFollowup, TlsClientAtCapExitsBusy) {
    const std::optional<std::uint16_t> port = startTlsServer({"--max-connections", "1"});
    ASSERT_TRUE(port.has_value());
    const int holder = silentConnect(*port);
    ASSERT_GE(holder, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const int rc = runToEnd({kClient, "--port", std::to_string(*port), "--tls-ca",
                             at("ca.pem").string(), "--token-file", at("server.token").string(),
                             "stats"},
                            at("busy.out"), at("busy.err"));
    const std::string err = fileText(at("busy.err"));
    ::close(holder);
    EXPECT_EQ(rc, server::kExitBusy) << err;
    EXPECT_TRUE(contains(err, "busy: the server serves at most 1 connections")) << err;
    EXPECT_FALSE(contains(err + fileText(at("busy.out")), token_));
}

// A TLS write to a peer that closed raises no SIGPIPE, even with SIGPIPE at
// its default action and no socket option set by the caller: the write
// fails with Closed or Error and the process lives.
TEST_F(TlsFollowup, TlsWriteToGonePeerRaisesNoSigpipe) {
    server::TlsConfig serverConfig;
    serverConfig.certFile = at("server.pem").string();
    serverConfig.keyFile = at("server.key").string();
    auto serverMade = server::makeServerTls(serverConfig);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<server::TlsContext>>(serverMade));
    server::TlsConfig clientConfig;
    clientConfig.caFile = at("ca.pem").string();
    auto clientMade = server::makeClientTls(clientConfig);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<server::TlsContext>>(clientMade));

    const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(listener, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
    ASSERT_EQ(::listen(listener, 1), 0);
    socklen_t size = sizeof addr;
    ASSERT_EQ(::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &size), 0);
    const int clientFd = silentConnect(ntohs(addr.sin_port));
    ASSERT_GE(clientFd, 0);
    const int serverFd = ::accept(listener, nullptr, nullptr);
    ::close(listener);
    ASSERT_GE(serverFd, 0);

    std::variant<std::unique_ptr<server::Stream>, std::string> serverSide = std::string("unset");
    std::thread handshake([&] {
        serverSide = server::wrapServer(
            serverFd, *std::get<std::shared_ptr<server::TlsContext>>(serverMade), -1, 10000);
    });
    auto clientSide = server::wrapClient(
        clientFd, *std::get<std::shared_ptr<server::TlsContext>>(clientMade), "127.0.0.1", -1,
        10000);
    handshake.join();
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<server::Stream>>(clientSide))
        << std::get<std::string>(clientSide);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<server::Stream>>(serverSide))
        << std::get<std::string>(serverSide);

    std::get<std::unique_ptr<server::Stream>>(serverSide).reset();
    ::close(serverFd);

    using Handler = void (*)(int);
    const Handler previous = ::signal(SIGPIPE, SIG_DFL);
    server::Stream& stream = *std::get<std::unique_ptr<server::Stream>>(clientSide);
    const std::string chunk(1 << 16, 'x');
    server::IoResult result = server::IoResult::Ok;
    for (int i = 0; i < 64 && result == server::IoResult::Ok; ++i) {
        result = stream.sendAll(chunk, -1, 2000);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ::signal(SIGPIPE, previous);
    EXPECT_TRUE(result == server::IoResult::Closed || result == server::IoResult::Error)
        << "every write to a closed peer succeeded";
    std::get<std::unique_ptr<server::Stream>>(clientSide).reset();
    ::close(clientFd);
}

// A peer that answers the ClientHello with the four bytes of a GSP1 length
// and then stalls makes graphstore_client exit 6 naming it within the
// client's handshake bound (kClientHandshakeTimeoutMs), not wait forever.
TEST_F(TlsFollowup, StalledPlaintextReplyIsBounded) {
    FakeServer fake([](int fd) -> bool {
        const std::array<char, 4> length = {0, 0, 0, 0x40};
        if (::send(fd, length.data(), length.size(), 0) != 4) {
            ADD_FAILURE() << "fake server send failed";
        }
        return true;
    });
    ASSERT_NE(fake.port(), 0);
    const auto start = Clock::now();
    const int rc = runToEnd({kClient, "--port", std::to_string(fake.port()), "--tls-ca",
                             at("ca.pem").string(), "stats"},
                            at("stalled.out"), at("stalled.err"));
    const auto spentMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    const std::string err = fileText(at("stalled.err"));
    EXPECT_EQ(rc, server::kExitProtocol) << err;
    EXPECT_TRUE(contains(err, "127.0.0.1:" + std::to_string(fake.port()))) << err;
    EXPECT_LT(spentMs, server::kClientHandshakeTimeoutMs + 5000) << "client ran " << spentMs << " ms";
}

// A plaintext reply whose length is above the small cap is refused at once
// with exit 6 naming the server, never sized as a buffer.
TEST_F(TlsFollowup, OversizedPlaintextReplyIsRefused) {
    FakeServer fake([](int fd) -> bool {
        const std::array<char, 4> length = {0x0F, static_cast<char>(0xFF), static_cast<char>(0xFF),
                                            static_cast<char>(0xFF)};
        if (::send(fd, length.data(), length.size(), 0) != 4) {
            ADD_FAILURE() << "fake server send failed";
        }
        return true;
    });
    ASSERT_NE(fake.port(), 0);
    const auto start = Clock::now();
    const int rc = runToEnd({kClient, "--port", std::to_string(fake.port()), "--tls-ca",
                             at("ca.pem").string(), "stats"},
                            at("big.out"), at("big.err"));
    const auto spentMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    const std::string err = fileText(at("big.err"));
    EXPECT_EQ(rc, server::kExitProtocol) << err;
    EXPECT_TRUE(contains(err, "127.0.0.1:" + std::to_string(fake.port()))) << err;
    EXPECT_TRUE(contains(err, "above the cap")) << err;
    EXPECT_LT(spentMs, 5000) << "client ran " << spentMs << " ms";
}

// A peer that hangs up mid-handshake is reported with the library's reason
// (an unexpected end of stream), not "unknown TLS error".
TEST_F(TlsFollowup, HangupMidHandshakeNamesEof) {
    FakeServer fake([](int fd) -> bool {
        std::array<char, 16> part{};
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 10000) > 0 && ::recv(fd, part.data(), part.size(), 0) < 0) {
            ADD_FAILURE() << "fake server recv failed";
        }
        ::shutdown(fd, SHUT_RDWR);
        return true;
    });
    ASSERT_NE(fake.port(), 0);
    const int rc = runToEnd({kClient, "--port", std::to_string(fake.port()), "--tls-ca",
                             at("ca.pem").string(), "stats"},
                            at("eof.out"), at("eof.err"));
    const std::string err = fileText(at("eof.err"));
    EXPECT_EQ(rc, server::kExitProtocol) << err;
    EXPECT_TRUE(contains(err, "unexpected eof")) << err;
    EXPECT_FALSE(contains(err, "unknown TLS error")) << err;
}

// A peer that answers with a GSP1 length of 8 and then one byte every 3 s
// makes graphstore_client exit 6 within one handshake bound in total
// (kClientHandshakeTimeoutMs), not one bound per byte.
TEST_F(TlsFollowup, TricklingPlaintextReplyIsBoundedInTotal) {
    FakeServer fake([](int fd) -> bool {
        const std::array<char, 4> length = {0, 0, 0, 8};
        if (::send(fd, length.data(), length.size(), 0) != 4) {
            ADD_FAILURE() << "fake server send failed";
            return true;
        }
        // One byte every 3 s; what the client sends (its ClientHello) is
        // dropped, and its close ends the trickle.
        std::array<char, 4096> sink{};
        for (int i = 0; i < 8; ++i) {
            const auto next = Clock::now() + std::chrono::milliseconds(3000);
            while (Clock::now() < next) {
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      next - Clock::now())
                                      .count();
                pollfd p{fd, POLLIN, 0};
                if (::poll(&p, 1, static_cast<int>(left)) > 0 &&
                    ::recv(fd, sink.data(), sink.size(), 0) <= 0) {
                    return true;
                }
            }
            const char zero = 0;
            if (::send(fd, &zero, 1, 0) != 1) {
                return true;
            }
        }
        return true;
    });
    ASSERT_NE(fake.port(), 0);
    const auto start = Clock::now();
    const int rc = runToEnd({kClient, "--port", std::to_string(fake.port()), "--tls-ca",
                             at("ca.pem").string(), "stats"},
                            at("trickle.out"), at("trickle.err"));
    const auto spentMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    const std::string err = fileText(at("trickle.err"));
    EXPECT_EQ(rc, server::kExitProtocol) << err;
    EXPECT_TRUE(contains(err, "127.0.0.1:" + std::to_string(fake.port()))) << err;
    EXPECT_LT(spentMs, server::kClientHandshakeTimeoutMs + 3000) << "client ran " << spentMs << " ms";
}

// A peer that resets the connection mid-handshake (an SO_LINGER 0 close
// after the ClientHello arrived) is reported with the OS reason, not
// "unknown TLS error".
TEST_F(TlsFollowup, ResetMidHandshakeNamesOsError) {
    FakeServer fake([](int fd) -> bool {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 10000) <= 0) {
            ADD_FAILURE() << "no ClientHello arrived";
        }
        linger reset{};
        reset.l_onoff = 1;
        reset.l_linger = 0;
        if (::setsockopt(fd, SOL_SOCKET, SO_LINGER, &reset, sizeof reset) != 0) {
            ADD_FAILURE() << "SO_LINGER failed";
        }
        ::close(fd);
        return false;
    });
    ASSERT_NE(fake.port(), 0);
    const int rc = runToEnd({kClient, "--port", std::to_string(fake.port()), "--tls-ca",
                             at("ca.pem").string(), "stats"},
                            at("reset.out"), at("reset.err"));
    const std::string err = fileText(at("reset.err"));
    EXPECT_EQ(rc, server::kExitProtocol) << err;
    EXPECT_TRUE(contains(err, "Connection reset by peer")) << err;
    EXPECT_FALSE(contains(err, "unknown TLS error")) << err;
}

// A TLS peer that hangs up after the handshake without its close alert ends
// the stream: readExact returns Closed, as protocol.h does at end of stream,
// not Error with a stale errno.
TEST_F(TlsFollowup, HangupAfterHandshakeWithoutCloseNotifyIsClosed) {
    server::TlsConfig serverConfig;
    serverConfig.certFile = at("server.pem").string();
    serverConfig.keyFile = at("server.key").string();
    auto serverMade = server::makeServerTls(serverConfig);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<server::TlsContext>>(serverMade));
    server::TlsConfig clientConfig;
    clientConfig.caFile = at("ca.pem").string();
    auto clientMade = server::makeClientTls(clientConfig);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<server::TlsContext>>(clientMade));

    const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(listener, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
    ASSERT_EQ(::listen(listener, 1), 0);
    socklen_t size = sizeof addr;
    ASSERT_EQ(::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &size), 0);
    const int clientFd = silentConnect(ntohs(addr.sin_port));
    ASSERT_GE(clientFd, 0);
    const int serverFd = ::accept(listener, nullptr, nullptr);
    ::close(listener);
    ASSERT_GE(serverFd, 0);

    std::variant<std::unique_ptr<server::Stream>, std::string> serverSide = std::string("unset");
    std::thread handshake([&] {
        serverSide = server::wrapServer(
            serverFd, *std::get<std::shared_ptr<server::TlsContext>>(serverMade), -1, 10000);
    });
    auto clientSide = server::wrapClient(
        clientFd, *std::get<std::shared_ptr<server::TlsContext>>(clientMade), "127.0.0.1", -1,
        10000);
    handshake.join();
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<server::Stream>>(clientSide))
        << std::get<std::string>(clientSide);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<server::Stream>>(serverSide))
        << std::get<std::string>(serverSide);

    // Freed without close(), so no close alert is sent before the socket
    // closes.
    std::get<std::unique_ptr<server::Stream>>(serverSide).reset();
    ::close(serverFd);

    server::Stream& stream = *std::get<std::unique_ptr<server::Stream>>(clientSide);
    std::string out;
    const server::IoResult read = stream.readExact(4, -1, out, 5000);
    EXPECT_EQ(read, server::IoResult::Closed)
        << "readExact returned " << static_cast<int>(read) << " for a peer that hung up";
    std::get<std::unique_ptr<server::Stream>>(clientSide).reset();
    ::close(clientFd);
}

// T18: a peer whose bytes start a TLS record but are no ClientHello is
// refused with the reason on the server's stderr, once for two such peers,
// and none of the peer's bytes reach stderr.
TEST_F(TlsFollowup, HandshakeFailureReasonOnServerStderrOnce) {
    const std::optional<std::uint16_t> port = startTlsServer({});
    ASSERT_TRUE(port.has_value());
    const std::string bogus = std::string("\x16\x03\x01\x00\x10", 5) + "QQPEERQQQQPEERQQ";
    for (int i = 0; i < 2; ++i) {
        const int fd = silentConnect(*port);
        ASSERT_GE(fd, 0);
        ASSERT_EQ(::send(fd, bogus.data(), bogus.size(), 0),
                  static_cast<ssize_t>(bogus.size()));
        const std::optional<long long> closedMs = msUntilClosed(fd, 10000);
        ::close(fd);
        ASSERT_TRUE(closedMs.has_value()) << "a bogus handshake was still open after 10 s";
    }
    const std::string err = fileText(at("server.err"));
    std::size_t lines = 0;
    for (std::size_t at = err.find("TLS connection refused: "); at != std::string::npos;
         at = err.find("TLS connection refused: ", at + 1)) {
        ++lines;
    }
    EXPECT_EQ(lines, 1u) << err;
    EXPECT_FALSE(contains(err, "QQPEER")) << err;
}

}  // namespace
