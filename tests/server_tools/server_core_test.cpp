#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "client.h"
#include "commands.h"
#include "db/durable_network.h"
#include "protocol.h"
#include "server.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::cli::LoadInput;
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

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_server_test_" + std::to_string(rng()));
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

// line with the digits after every "lookup_ns=" and "open_us=" replaced by T.
std::string maskTimings(std::string text) {
    for (const std::string key : {"lookup_ns=", "open_us="}) {
        std::size_t at = 0;
        while ((at = text.find(key, at)) != std::string::npos) {
            const std::size_t start = at + key.size();
            std::size_t end = start;
            while (end < text.size() && std::isdigit(static_cast<unsigned char>(text[end]))) {
                ++end;
            }
            text = text.substr(0, start) + "T" + text.substr(end);
            at = start;
        }
    }
    return text;
}

// A fresh store at path holding the users of usersFile, loaded the way the
// load command loads it; null after a failed check.
std::unique_ptr<DurableNetwork> loadStore(const std::string& path, const std::string& usersFile) {
    auto opened = DurableNetwork::open(path);
    EXPECT_TRUE(opened.ok()) << opened.status().message();
    if (!opened.ok()) {
        return nullptr;
    }
    std::unique_ptr<DurableNetwork> net = std::move(opened).value();
    Session session{path, *net, 0};
    LoadInput input;
    std::ostringstream out;
    std::ostringstream err;
    const int read = graphstore::cli::readLoadInput({"load", usersFile}, input, err);
    EXPECT_EQ(read, 0) << err.str();
    const int stored = read == 0 ? graphstore::cli::storeLoad(session, input, out, err) : read;
    EXPECT_EQ(stored, 0) << err.str();
    if (stored != 0) {
        (void)net->close();
        return nullptr;
    }
    return net;
}

Response runDirect(Session& session, const std::string& line) {
    std::ostringstream out;
    std::ostringstream err;
    const int code =
        graphstore::cli::runCommand(session, graphstore::cli::splitWords(line), out, err);
    return {code, out.str(), err.str()};
}

// The connection, or a failed check naming the ClientError.
std::optional<Connection> openConnection(std::uint16_t port) {
    auto opened = Connection::open(kHost, port);
    if (auto* error = std::get_if<ClientError>(&opened)) {
        ADD_FAILURE() << "Connection::open: code " << error->code << " " << error->message;
        return std::nullopt;
    }
    return std::move(std::get<Connection>(opened));
}

// The response, or code -1 with the ClientError text on err.
Response callLine(Connection& connection, const std::string& line) {
    auto answered = connection.call(line);
    if (auto* error = std::get_if<ClientError>(&answered)) {
        return {-1, "", "ClientError " + std::to_string(error->code) + ": " + error->message};
    }
    return std::get<Response>(answered);
}

// ---- raw-socket helpers: bytes on the wire without the Connection class ----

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
// of the n bytes, Timeout when nothing arrived before the deadline.
Read readRaw(int fd, std::size_t n, std::string& bytes) {
    bytes.clear();
    const auto deadline = Clock::now() + kWait;
    while (bytes.size() < n) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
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
        char buffer[65536];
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
// decodeResponse. Truncated when the stream ends inside the frame.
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

std::string u32BigEndian(std::uint32_t value) {
    std::string bytes(4, '\0');
    for (int i = 3; i >= 0; --i) {
        bytes[static_cast<std::size_t>(i)] = static_cast<char>(value & 0xFF);
        value >>= 8;
    }
    return bytes;
}

const char* const kGreeting = "graphstore_server protocol=1\n";

// A raw socket past the magic and the greeting, -1 after a failed check.
int rawHandshake(std::uint16_t port) {
    const int fd = rawConnect(port);
    if (fd < 0) {
        return -1;
    }
    sendBytes(fd, "GSP1");
    const RawFrame greeting = readRawFrame(fd);
    EXPECT_EQ(greeting.status, Read::Bytes);
    EXPECT_TRUE(greeting.response.has_value());
    if (greeting.status != Read::Bytes || !greeting.response) {
        ::close(fd);
        return -1;
    }
    EXPECT_EQ(greeting.response->code, 0);
    EXPECT_EQ(greeting.response->out, kGreeting);
    EXPECT_EQ(greeting.response->err, "");
    return fd;
}

// A runner that throws for the word boom and otherwise runs the command.
int boomRunner(Session& session, const std::vector<std::string>& words, std::ostream& out,
               std::ostream& err) {
    if (!words.empty() && words[0] == "boom") {
        throw std::runtime_error("injected");
    }
    return graphstore::cli::runCommand(session, words, out, err);
}

// One store under a scratch dir and a Server over it running on its own
// thread; TearDown stops the server, joins run() and closes the store.
class ServerCore : public ::testing::Test {
protected:
    void TearDown() override {
        stopServer();
        if (net_) {
            (void)net_->close();
            net_.reset();
        }
    }

    bool openStore(const std::string& usersFile) {
        path_ = (dir_.path() / "store.gsdb").string();
        net_ = loadStore(path_, usersFile);
        if (!net_) {
            return false;
        }
        session_ = std::make_unique<Session>(Session{path_, *net_, 0});
        return true;
    }

    bool startServer(ServerOptions options = {}) {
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
        EXPECT_NE(server_->port(), 0);
        runReturned_ = false;
        runThread_ = std::thread([this] {
            server_->run();
            runReturned_ = true;
        });
        return true;
    }

    // Stops the server and joins run(); whether run() returned within
    // kWait of stop().
    bool stopServer() {
        if (!server_) {
            return true;
        }
        server_->stop();
        const auto deadline = Clock::now() + kWait;
        while (!runReturned_ && Clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        const bool returned = runReturned_;
        if (runThread_.joinable()) {
            runThread_.join();
        }
        server_.reset();
        return returned;
    }

    std::uint16_t port() const { return server_->port(); }

    ScratchDir dir_;
    std::string path_;
    std::unique_ptr<DurableNetwork> net_;
    std::unique_ptr<Session> session_;
    std::unique_ptr<Server> server_;
    std::thread runThread_;
    std::atomic<bool> runReturned_{false};
};

// M-001-S1-gjiu normal: over loopback each of path; distance; groups and
// groups --list; suggest; friends and user with and without --scan; stats;
// verify; checkpoint; help; add-user; add-friend; remove-friend and an unknown
// command gives the code and stdout and stderr that runCommand gives on the
// same store with lookup_ns and open_us values masked.
TEST_F(ServerCore, M8CommandParity_M_001_S1_gjiu) {
    ASSERT_TRUE(openStore(dataFile("small_users.txt")));
    ASSERT_TRUE(startServer());

    // The runCommand side runs on a second store loaded from the same file
    // and given the same commands in the same order, so the mutations land
    // on equal stores.
    ScratchDir oracleDir;
    const std::string oraclePath = (oracleDir.path() / "store.gsdb").string();
    std::unique_ptr<DurableNetwork> oracleNet = loadStore(oraclePath, dataFile("small_users.txt"));
    ASSERT_NE(oracleNet, nullptr);
    Session oracle{oraclePath, *oracleNet, 0};

    std::optional<Connection> connection = openConnection(port());
    ASSERT_TRUE(connection.has_value());

    const std::vector<std::string> lines = {
        "path 0 3",
        "path 0 8",
        "distance 0 2",
        "groups",
        "groups --list",
        "suggest 0",
        "friends 2",
        "friends 2 --scan",
        "user 2",
        "user 2 --scan",
        "stats",
        "verify",
        "checkpoint",
        "help",
        "add-user Gil Harrow 1988 12345",
        "add-friend 9 0",
        "remove-friend 0 1",
        "friends 0",
        "user 9",
        "stats",
        "frobnicate 1 2",
        "user 99",
    };
    for (const std::string& line : lines) {
        const Response expected = runDirect(oracle, line);
        const Response got = callLine(*connection, line);
        std::string expectedErr = expected.err;
        for (std::size_t at = 0; (at = expectedErr.find(oraclePath, at)) != std::string::npos;
             at += path_.size()) {
            expectedErr.replace(at, oraclePath.size(), path_);
        }
        EXPECT_EQ(got.code, expected.code) << line << "\n" << got.err;
        EXPECT_EQ(maskTimings(got.out), maskTimings(expected.out)) << line;
        EXPECT_EQ(got.err, expectedErr) << line;
    }
    EXPECT_EQ(net_->numUsers(), 10u);
    (void)oracleNet->close();
}

// M-001-S2-gjiu: tests/server_tools/protocol_test.cpp ServerProtocol.M8FrameRoundTrip.

// M-001-S4-gjiu edge: 8 client threads each send 100 requests mixing user
// stats friends and path reads with add-user and add-friend between their own
// new users; every response has code 0; afterwards numUsers equals the start
// count plus the acked add-users and every acked friendship is in friendsOf;
// the tsan CI job reports zero ThreadSanitizer warnings.
TEST_F(ServerCore, M8ConcurrentMixedClients_M_001_S4_gjiu) {
    ASSERT_TRUE(openStore(dataFile("small_users.txt")));
    ASSERT_TRUE(startServer());
    const std::size_t startUsers = net_->numUsers();
    ASSERT_EQ(startUsers, 9u);

    constexpr int kClients = 8;
    constexpr int kRequests = 100;
    struct ClientLog {
        int answered = 0;
        std::vector<std::string> failures;
        std::vector<std::size_t> users;
        std::vector<std::pair<std::size_t, std::size_t>> friendships;
    };
    std::vector<ClientLog> logs(kClients);
    std::vector<std::thread> clients;
    for (int c = 0; c < kClients; ++c) {
        clients.emplace_back([&, c] {
            ClientLog& log = logs[static_cast<std::size_t>(c)];
            auto opened = Connection::open(kHost, port());
            if (auto* error = std::get_if<ClientError>(&opened)) {
                log.failures.push_back("open: " + error->message);
                return;
            }
            Connection connection = std::move(std::get<Connection>(opened));
            std::mt19937_64 rng(1000 + static_cast<std::uint64_t>(c));
            std::uniform_int_distribution<std::size_t> idOf(0, 8);
            std::vector<std::size_t> unpaired;
            int named = 0;
            for (int i = 0; i < kRequests; ++i) {
                std::string line;
                switch (i % 5) {
                case 0: line = "user " + std::to_string(idOf(rng)); break;
                case 1: line = "stats"; break;
                case 2: line = "friends " + std::to_string(idOf(rng)); break;
                case 3:
                    line = "path " + std::to_string(idOf(rng)) + " " + std::to_string(idOf(rng));
                    break;
                default:
                    if (unpaired.size() < 2) {
                        line = "add-user t" + std::to_string(c) + " n" + std::to_string(named++) +
                               " 1990 10001";
                    } else {
                        const std::size_t a = unpaired[unpaired.size() - 2];
                        const std::size_t b = unpaired[unpaired.size() - 1];
                        line = "add-friend " + std::to_string(a) + " " + std::to_string(b);
                    }
                    break;
                }
                const Response got = callLine(connection, line);
                if (got.code != 0) {
                    log.failures.push_back(line + " -> code " + std::to_string(got.code) + " " + got.err);
                    continue;
                }
                ++log.answered;
                if (line.rfind("add-user ", 0) == 0) {
                    const std::string marker = "added user id=";
                    const std::size_t at = got.out.find(marker);
                    if (at == std::string::npos) {
                        log.failures.push_back(line + " -> stdout " + got.out);
                        continue;
                    }
                    const std::size_t id = std::stoull(got.out.substr(at + marker.size()));
                    log.users.push_back(id);
                    unpaired.push_back(id);
                } else if (line.rfind("add-friend ", 0) == 0) {
                    const std::size_t b = unpaired.back();
                    unpaired.pop_back();
                    const std::size_t a = unpaired.back();
                    unpaired.pop_back();
                    log.friendships.emplace_back(a, b);
                }
            }
        });
    }
    for (std::thread& client : clients) {
        client.join();
    }

    std::size_t ackedUsers = 0;
    for (const ClientLog& log : logs) {
        EXPECT_TRUE(log.failures.empty()) << log.failures.size() << " failures, first: "
                                          << (log.failures.empty() ? "" : log.failures[0]);
        EXPECT_EQ(log.answered, kRequests);
        ackedUsers += log.users.size();
    }
    EXPECT_EQ(ackedUsers, static_cast<std::size_t>(kClients) * 14u);
    EXPECT_EQ(net_->numUsers(), startUsers + ackedUsers);
    for (const ClientLog& log : logs) {
        EXPECT_EQ(log.friendships.size(), 6u);
        for (const auto& [a, b] : log.friendships) {
            auto ofA = net_->friendsOf(a);
            auto ofB = net_->friendsOf(b);
            ASSERT_TRUE(ofA.ok()) << ofA.status().message();
            ASSERT_TRUE(ofB.ok()) << ofB.status().message();
            EXPECT_NE(std::find(ofA.value().begin(), ofA.value().end(), b), ofA.value().end())
                << a << " lacks friend " << b;
            EXPECT_NE(std::find(ofB.value().begin(), ofB.value().end(), a), ofB.value().end())
                << b << " lacks friend " << a;
        }
    }
}

// M-001-S5-gjiu edge: with maxConnections 2 a third connection receives one
// code 5 frame whose stderr names the cap 2 and then end of stream; the first
// two keep answering; after one closes a new connection receives the
// greeting.
TEST_F(ServerCore, M8ConnectionCapBusy_M_001_S5_gjiu) {
    ASSERT_TRUE(openStore(dataFile("small_users.txt")));
    ServerOptions options;
    options.maxConnections = 2;
    ASSERT_TRUE(startServer(options));

    std::optional<Connection> first = openConnection(port());
    std::optional<Connection> second = openConnection(port());
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());

    const int third = rawConnect(port());
    ASSERT_GE(third, 0);
    sendBytes(third, "GSP1");
    const RawFrame busy = readRawFrame(third);
    ASSERT_EQ(busy.status, Read::Bytes);
    ASSERT_TRUE(busy.response.has_value());
    EXPECT_EQ(busy.response->code, 5);
    EXPECT_EQ(busy.response->out, "");
    EXPECT_EQ(busy.response->err, "busy: the server serves at most 2 connections\n");
    EXPECT_EQ(readRawFrame(third).status, Read::EndOfStream);
    ::close(third);

    auto refused = Connection::open(kHost, port());
    ASSERT_TRUE(std::holds_alternative<ClientError>(refused));
    EXPECT_EQ(std::get<ClientError>(refused).code, 5);
    EXPECT_NE(std::get<ClientError>(refused).message.find("at most 2 connections"), std::string::npos)
        << std::get<ClientError>(refused).message;

    EXPECT_EQ(callLine(*first, "stats").code, 0);
    EXPECT_EQ(callLine(*second, "stats").code, 0);
    EXPECT_GE(server_->busyRefused(), 2u);

    first.reset();
    // The closed connection's slot is freed by its own thread as it exits,
    // so a new connection is tried until it gets the greeting.
    const auto deadline = Clock::now() + kWait;
    std::optional<Response> greeting;
    while (!greeting && Clock::now() < deadline) {
        const int fd = rawConnect(port());
        ASSERT_GE(fd, 0);
        sendBytes(fd, "GSP1");
        const RawFrame frame = readRawFrame(fd);
        ::close(fd);
        ASSERT_EQ(frame.status, Read::Bytes);
        ASSERT_TRUE(frame.response.has_value());
        if (frame.response->code == 0) {
            greeting = frame.response;
        } else {
            ASSERT_EQ(frame.response->code, 5) << frame.response->err;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    ASSERT_TRUE(greeting.has_value()) << "no greeting within 10 s after a connection closed";
    EXPECT_EQ(greeting->out, kGreeting);
    EXPECT_EQ(greeting->err, "");
    EXPECT_EQ(callLine(*second, "stats").code, 0);
}

// M-001-S6-gjiu edge: stop() while 4 clients loop requests and one client has
// sent half a length prefix: every response a client received decodes whole;
// every client then reads end of stream; run() returns within 10 s and
// DurableNetwork close() returns Ok.
TEST_F(ServerCore, M8StopFinishesInFlight_M_001_S6_gjiu) {
    ASSERT_TRUE(openStore(dataFile("small_users.txt")));
    ASSERT_TRUE(startServer());

    const int half = rawHandshake(port());
    ASSERT_GE(half, 0);
    sendBytes(half, std::string("\x00\x00", 2));

    constexpr int kClients = 4;
    struct LoopLog {
        std::atomic<int> answered{0};
        bool ended = false;
        std::vector<std::string> failures;
    };
    std::vector<LoopLog> logs(kClients);
    std::vector<std::thread> clients;
    for (int c = 0; c < kClients; ++c) {
        clients.emplace_back([&, c] {
            LoopLog& log = logs[static_cast<std::size_t>(c)];
            const int fd = rawHandshake(port());
            if (fd < 0) {
                log.failures.push_back("handshake failed");
                return;
            }
            const std::string request = graphstore::server::encodeRequest(
                c % 2 == 0 ? "stats" : "friends " + std::to_string(c));
            const auto deadline = Clock::now() + std::chrono::seconds(60);
            while (Clock::now() < deadline) {
                sendBytes(fd, request);
                const RawFrame frame = readRawFrame(fd);
                if (frame.status == Read::EndOfStream) {
                    log.ended = true;
                    break;
                }
                if (frame.status != Read::Bytes) {
                    log.failures.push_back(frame.status == Read::Truncated ? "truncated frame"
                                                                           : "no answer within 10 s");
                    break;
                }
                if (!frame.response || frame.response->code != 0) {
                    log.failures.push_back("response did not decode with code 0");
                    break;
                }
                ++log.answered;
            }
            ::close(fd);
        });
    }

    const auto busyBy = Clock::now() + kWait;
    auto allAnswered = [&] {
        return std::all_of(logs.begin(), logs.end(),
                           [](const LoopLog& log) { return log.answered >= 5; });
    };
    while (!allAnswered() && Clock::now() < busyBy) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(allAnswered()) << "the clients were not answered before stop()";

    const bool returned = stopServer();
    EXPECT_TRUE(returned) << "run() did not return within 10 s of stop()";
    for (std::thread& client : clients) {
        client.join();
    }
    for (int c = 0; c < kClients; ++c) {
        const LoopLog& log = logs[static_cast<std::size_t>(c)];
        EXPECT_TRUE(log.failures.empty()) << "client " << c << ": "
                                          << (log.failures.empty() ? "" : log.failures[0]);
        EXPECT_TRUE(log.ended) << "client " << c << " did not read end of stream";
    }
    EXPECT_EQ(readRawFrame(half).status, Read::EndOfStream);
    ::close(half);

    const auto closed = net_->close();
    EXPECT_TRUE(closed.ok()) << closed.message();
    net_.reset();
}

// M-001-S7-gjiu error: a wrong 4-byte magic and a request frame of 65537
// bytes each receive one code 6 frame naming the reason and then end of
// stream; a request of exactly 65536 bytes is answered with code 2; a second
// open connection keeps answering.
TEST_F(ServerCore, M8ProtocolErrors_M_001_S7_gjiu) {
    ASSERT_TRUE(openStore(dataFile("small_users.txt")));
    ASSERT_TRUE(startServer());
    std::optional<Connection> other = openConnection(port());
    ASSERT_TRUE(other.has_value());

    const int badMagic = rawConnect(port());
    ASSERT_GE(badMagic, 0);
    sendBytes(badMagic, "GSPX");
    const RawFrame magicFrame = readRawFrame(badMagic);
    ASSERT_EQ(magicFrame.status, Read::Bytes);
    ASSERT_TRUE(magicFrame.response.has_value());
    EXPECT_EQ(magicFrame.response->code, 6);
    EXPECT_EQ(magicFrame.response->err.rfind("protocol: bad magic", 0), 0u)
        << magicFrame.response->err;
    EXPECT_EQ(readRawFrame(badMagic).status, Read::EndOfStream);
    ::close(badMagic);
    EXPECT_EQ(callLine(*other, "stats").code, 0);

    const int oversize = rawHandshake(port());
    ASSERT_GE(oversize, 0);
    sendBytes(oversize, u32BigEndian(65537));
    const RawFrame sizeFrame = readRawFrame(oversize);
    ASSERT_EQ(sizeFrame.status, Read::Bytes);
    ASSERT_TRUE(sizeFrame.response.has_value());
    EXPECT_EQ(sizeFrame.response->code, 6);
    EXPECT_EQ(sizeFrame.response->err.rfind(
                  "protocol: request of 65537 bytes is above the cap of 65536", 0),
              0u)
        << sizeFrame.response->err;
    EXPECT_EQ(readRawFrame(oversize).status, Read::EndOfStream);
    ::close(oversize);
    EXPECT_EQ(callLine(*other, "stats").code, 0);

    std::optional<Connection> atCap = openConnection(port());
    ASSERT_TRUE(atCap.has_value());
    const Response largest = callLine(*atCap, std::string(65536, 'x'));
    EXPECT_EQ(largest.code, 2) << largest.err.substr(0, 200);
    EXPECT_EQ(largest.err.rfind("usage: unknown command xxx", 0), 0u) << largest.err.substr(0, 200);
    EXPECT_EQ(callLine(*atCap, "stats").code, 0);
    EXPECT_EQ(callLine(*other, "stats").code, 0);
}

// M-001-S8-gjiu error: load with a users file argument receives code 2 and
// the stderr line that starts with 'load: not served over the network' and
// stats answers the same before and after.
TEST_F(ServerCore, M8LoadRefused_M_001_S8_gjiu) {
    ASSERT_TRUE(openStore(dataFile("small_users.txt")));
    ASSERT_TRUE(startServer());
    std::optional<Connection> connection = openConnection(port());
    ASSERT_TRUE(connection.has_value());

    const Response before = callLine(*connection, "stats");
    ASSERT_EQ(before.code, 0) << before.err;
    EXPECT_EQ(before.out.rfind("stats users=9 ", 0), 0u) << before.out;

    for (const std::string& line : {"load " + dataFile("small_users.txt"),
                                    "load " + dataFile("small_users.txt") + " --replace"}) {
        const Response refused = callLine(*connection, line);
        EXPECT_EQ(refused.code, 2) << line;
        EXPECT_EQ(refused.err,
                  "load: not served over the network; load the store with graphstore load before "
                  "starting the server\n")
            << line;
    }

    const Response after = callLine(*connection, "stats");
    EXPECT_EQ(after.code, 0) << after.err;
    EXPECT_EQ(maskTimings(after.out), maskTimings(before.out));
    EXPECT_EQ(net_->numUsers(), 9u);
}

// M-001-S9-gjiu error: a client sends groups --list on a 2000-user generated
// store and closes its socket without reading; the test process is not killed
// by SIGPIPE and a new connection answers stats with code 0.
TEST_F(ServerCore, M8PeerGoneMidResponse_M_001_S9_gjiu) {
    const std::string usersFile = (dir_.path() / "users2000.txt").string();
    std::ostringstream genOut;
    std::ostringstream genErr;
    ASSERT_EQ(graphstore::cli::generateUsersFile(usersFile, 2000, 1000, 7, genOut, genErr), 0)
        << genErr.str();
    ASSERT_TRUE(openStore(usersFile));
    ASSERT_TRUE(startServer());

    // Several rounds, each closing with a reset so the server's send meets a
    // peer that is gone.
    for (int round = 0; round < 5; ++round) {
        const int fd = rawHandshake(port());
        ASSERT_GE(fd, 0);
        sendBytes(fd, graphstore::server::encodeRequest("groups --list"));
        const linger reset{1, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
        ::close(fd);
    }

    std::optional<Connection> connection = openConnection(port());
    ASSERT_TRUE(connection.has_value());
    const Response stats = callLine(*connection, "stats");
    EXPECT_EQ(stats.code, 0) << stats.err;
    EXPECT_EQ(stats.out.rfind("stats users=2000 ", 0), 0u) << stats.out;
    const Response groups = callLine(*connection, "groups --list");
    EXPECT_EQ(groups.code, 0) << groups.err;
}

// M-001-S10-gjiu error: a zero-byte request and a whitespace-only request each
// receive code 2 with the stderr runCommand gives for no words and the
// connection keeps answering; a server built with a test runner that throws
// std::runtime_error for the word boom answers boom with code 4 and the
// exception text on stderr and then answers stats with code 0 on the same
// connection.
TEST_F(ServerCore, M8EmptyRequestAndThrow_M_001_S10_gjiu) {
    ASSERT_TRUE(openStore(dataFile("small_users.txt")));
    ASSERT_TRUE(startServer());
    {
        std::optional<Connection> connection = openConnection(port());
        ASSERT_TRUE(connection.has_value());
        for (const std::string& line : {std::string(), std::string(" \t\r  \t")}) {
            const Response empty = callLine(*connection, line);
            EXPECT_EQ(empty.code, 2) << "'" << line << "' " << empty.err;
            EXPECT_EQ(empty.out, "");
            EXPECT_EQ(empty.err, "usage: unknown command ; help lists the commands\n");
            EXPECT_EQ(callLine(*connection, "stats").code, 0);
        }
    }
    ASSERT_TRUE(stopServer());

    ServerOptions throwing;
    throwing.runner = boomRunner;
    ASSERT_TRUE(startServer(throwing));
    std::optional<Connection> connection = openConnection(port());
    std::optional<Connection> writer = openConnection(port());
    ASSERT_TRUE(connection.has_value());
    ASSERT_TRUE(writer.has_value());

    const Response boom = callLine(*connection, "boom");
    EXPECT_EQ(boom.code, 4);
    EXPECT_EQ(boom.err, "injected\n");
    const Response stats = callLine(*connection, "stats");
    EXPECT_EQ(stats.code, 0) << stats.err;
    EXPECT_EQ(stats.out.rfind("stats users=9 ", 0), 0u) << stats.out;

    // A write needs the gate exclusive, so it is answered only once the
    // throwing request released its shared hold.
    const Response added = callLine(*writer, "add-user Ivo Pell 1970 20002");
    EXPECT_EQ(added.code, 0) << added.err;
    EXPECT_EQ(added.out, "added user id=9\n");
    EXPECT_EQ(callLine(*connection, "boom").code, 4);
    EXPECT_EQ(callLine(*writer, "add-friend 9 0").code, 0);
}

}  // namespace
