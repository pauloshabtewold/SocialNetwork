#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>

#include "client.h"
#include "commands.h"
#include "db/durable_network.h"
#include "protocol.h"
#include "server.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::cli::Session;
using graphstore::server::ClientError;
using graphstore::server::Connection;
using graphstore::server::Response;
using graphstore::server::Server;
using graphstore::server::ServerOptions;

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr const char* kHost = "127.0.0.1";
constexpr auto kWait = std::chrono::seconds(10);
const char* const kGreeting = "graphstore_server protocol=1\n";
const char* const kIdleOneSecond = "idle: no request for 1 seconds; connection closed\n";

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m9_idle_test_" + std::to_string(rng()));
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

void sendBytes(int fd, const std::string& bytes) {
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const ssize_t n = ::send(fd, bytes.data() + sent, bytes.size() - sent, flags);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return;
        }
        sent += static_cast<std::size_t>(n);
    }
}

// A loopback TCP socket connected to port, -1 after a failed check.
int rawConnect(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        ADD_FAILURE() << "socket errno " << errno;
        return -1;
    }
#ifdef SO_NOSIGPIPE
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    ::inet_pton(AF_INET, kHost, &address.sin_addr);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        ADD_FAILURE() << "connect errno " << errno;
        ::close(fd);
        return -1;
    }
    return fd;
}

enum class Read { Bytes, EndOfStream, Truncated, Timeout };

// Reads exactly n bytes into bytes. EndOfStream when the peer ended (end of
// stream or reset) before the first byte, Truncated when it ended after some
// of the n bytes, Timeout when nothing arrived within kWait.
Read readRaw(int fd, std::size_t n, std::string& bytes) {
    bytes.clear();
    const auto deadline = Clock::now() + kWait;
    while (bytes.size() < n) {
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        if (left.count() <= 0) {
            return Read::Timeout;
        }
        pollfd waiting{fd, POLLIN, 0};
        const int ready = ::poll(&waiting, 1, static_cast<int>(left.count()));
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready == 0) {
            return Read::Timeout;
        }
        char buffer[4096];
        const std::size_t want = std::min(n - bytes.size(), sizeof(buffer));
        const ssize_t got = ::recv(fd, buffer, want, 0);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            return bytes.empty() ? Read::EndOfStream : Read::Truncated;
        }
        bytes.append(buffer, static_cast<std::size_t>(got));
    }
    return Read::Bytes;
}

struct RawFrame {
    Read status;
    std::optional<Response> response;
};

// One response frame: u32 big-endian length, then the payload decoded with
// decodeResponse.
RawFrame readRawFrame(int fd) {
    std::string prefix;
    const Read head = readRaw(fd, 4, prefix);
    if (head != Read::Bytes) {
        return {head, std::nullopt};
    }
    std::uint32_t length = 0;
    for (const char c : prefix) {
        length = (length << 8) | static_cast<unsigned char>(c);
    }
    std::string payload;
    const Read body = readRaw(fd, length, payload);
    if (body != Read::Bytes) {
        return {body == Read::Timeout ? Read::Timeout : Read::Truncated, std::nullopt};
    }
    return {Read::Bytes, graphstore::server::decodeResponse(payload)};
}

// A raw socket past the magic and the greeting, retried while the server
// answers busy (its only slot not yet freed); -1 after a failed check.
int handshakeWhenFree(std::uint16_t port) {
    const auto deadline = Clock::now() + kWait;
    while (Clock::now() < deadline) {
        const int fd = rawConnect(port);
        if (fd < 0) {
            return -1;
        }
        sendBytes(fd, "GSP1");
        const RawFrame frame = readRawFrame(fd);
        if (frame.status != Read::Bytes || !frame.response) {
            ADD_FAILURE() << "no decodable greeting or busy frame";
            ::close(fd);
            return -1;
        }
        if (frame.response->code == 0) {
            EXPECT_EQ(frame.response->out, kGreeting);
            EXPECT_EQ(frame.response->err, "");
            return fd;
        }
        EXPECT_EQ(frame.response->code, 5) << frame.response->err;
        ::close(fd);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ADD_FAILURE() << "no greeting within 10 s";
    return -1;
}

// A Connection, retried while the server answers busy; nothing after a
// failed check.
std::optional<Connection> connectWhenFree(std::uint16_t port) {
    const auto deadline = Clock::now() + kWait;
    while (Clock::now() < deadline) {
        auto opened = Connection::open(kHost, port);
        if (auto* connection = std::get_if<Connection>(&opened)) {
            return std::move(*connection);
        }
        const ClientError& error = std::get<ClientError>(opened);
        if (error.code != 5) {
            ADD_FAILURE() << "Connection::open: code " << error.code << " " << error.message;
            return std::nullopt;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ADD_FAILURE() << "Connection::open still busy after 10 s";
    return std::nullopt;
}

// The response, or code -1 with the ClientError text on err.
Response callLine(Connection& connection, const std::string& line) {
    auto answered = connection.call(line);
    if (auto* error = std::get_if<ClientError>(&answered)) {
        return {-1, "", "ClientError " + std::to_string(error->code) + ": " + error->message};
    }
    return std::get<Response>(answered);
}

// The next frame on fd is the one idle frame for a 1 second timeout, then
// the server ends the stream.
void expectIdleFrameThenClose(int fd) {
    const RawFrame idle = readRawFrame(fd);
    ASSERT_EQ(idle.status, Read::Bytes) << "no frame from the server within 10 s of idling";
    ASSERT_TRUE(idle.response.has_value());
    EXPECT_EQ(idle.response->code, 6);
    EXPECT_EQ(idle.response->out, "");
    EXPECT_EQ(idle.response->err, kIdleOneSecond);
    EXPECT_EQ(readRawFrame(fd).status, Read::EndOfStream);
}

// A store of two users under a scratch dir and a Server over it running on
// its own thread; TearDown stops the server, joins run() and closes the store.
class IdleTimeout : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = (dir_.path() / "store.gsdb").string();
        auto opened = DurableNetwork::open(path_);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        net_ = std::move(opened).value();
        ASSERT_TRUE(net_->addUser("Ann Lee", 1990, 12345).ok());
        ASSERT_TRUE(net_->addUser("Bo Rand", 1985, 54321).ok());
        session_ = std::make_unique<Session>(Session{path_, *net_, 0});
    }

    void TearDown() override {
        if (server_) {
            server_->stop();
            if (runThread_.joinable()) {
                runThread_.join();
            }
            server_.reset();
        }
        if (net_) {
            (void)net_->close();
            net_.reset();
        }
    }

    bool startServer(const ServerOptions& options) {
        auto started = Server::start(*session_, options);
        if (auto* error = std::get_if<std::string>(&started)) {
            ADD_FAILURE() << "Server::start: " << *error;
            return false;
        }
        server_ = std::move(std::get<std::unique_ptr<Server>>(started));
        if (!server_) {
            ADD_FAILURE() << "Server::start returned no server";
            return false;
        }
        runThread_ = std::thread([this] { server_->run(); });
        return true;
    }

    std::uint16_t port() const { return server_->port(); }

    ScratchDir dir_;
    std::string path_;
    std::unique_ptr<DurableNetwork> net_;
    std::unique_ptr<Session> session_;
    std::unique_ptr<Server> server_;
    std::thread runThread_;
};

// M-001-S2-dpvz normal: with idleTimeoutSeconds 1 and maxConnections 1, a
// connection that sends nothing (before the magic, and again after the
// greeting) gets one code 6 frame 'idle: no request for 1 seconds;
// connection closed' and is closed, and the next connection is then served.
TEST_F(IdleTimeout, IdleConnectionClosedAndSlotReused_M_001_S2_dpvz) {
    ServerOptions options;
    options.idleTimeoutSeconds = 1;
    options.maxConnections = 1;
    ASSERT_TRUE(startServer(options));

    const int silent = rawConnect(port());
    ASSERT_GE(silent, 0);
    expectIdleFrameThenClose(silent);
    ::close(silent);

    const int greeted = handshakeWhenFree(port());
    ASSERT_GE(greeted, 0);
    expectIdleFrameThenClose(greeted);
    ::close(greeted);

    std::optional<Connection> next = connectWhenFree(port());
    ASSERT_TRUE(next.has_value());
    const Response stats = callLine(*next, "stats");
    EXPECT_EQ(stats.code, 0) << stats.err;
    EXPECT_EQ(stats.out.rfind("stats users=2 ", 0), 0u) << stats.out;
}

// M-001-S4-dpvz edge: with idleTimeoutSeconds 1, five requests sent 500 ms
// apart on one connection are all answered.
TEST_F(IdleTimeout, ActiveConnectionServed_M_001_S4_dpvz) {
    ServerOptions options;
    options.idleTimeoutSeconds = 1;
    options.maxConnections = 1;
    ASSERT_TRUE(startServer(options));

    std::optional<Connection> connection = connectWhenFree(port());
    ASSERT_TRUE(connection.has_value());
    for (int i = 1; i <= 5; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const Response stats = callLine(*connection, "stats");
        EXPECT_EQ(stats.code, 0) << "request " << i << ": " << stats.err;
        EXPECT_EQ(stats.out.rfind("stats users=2 ", 0), 0u) << "request " << i << ": " << stats.out;
    }
}

// M-001-S4-dpvz edge: with idleTimeoutSeconds 0 a connection idle for 2 s is
// still served.
TEST_F(IdleTimeout, ZeroMeansNoTimeout_M_001_S4_dpvz) {
    ServerOptions options;
    options.idleTimeoutSeconds = 0;
    options.maxConnections = 1;
    ASSERT_TRUE(startServer(options));

    std::optional<Connection> connection = connectWhenFree(port());
    ASSERT_TRUE(connection.has_value());
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const Response stats = callLine(*connection, "stats");
    EXPECT_EQ(stats.code, 0) << stats.err;
    EXPECT_EQ(stats.out.rfind("stats users=2 ", 0), 0u) << stats.out;
}

}  // namespace
