#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "client.h"
#include "commands.h"
#include "db/durable_network.h"
#include "m11f_support.h"
#include "protocol.h"
#include "replication.h"
#include "server.h"
#include "storage/crc32.h"
#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/user_store.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::cli::LoadInput;
using graphstore::cli::Session;
using graphstore::server::ClientError;
using graphstore::server::Connection;
using graphstore::server::Follower;
using graphstore::server::IoResult;
using graphstore::server::Response;
using graphstore::server::Server;
using graphstore::server::ServerOptions;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::UserRow;
using graphstore::test::m11f::ScratchDir;
using Clock = std::chrono::steady_clock;

constexpr const char* kHost = "127.0.0.1";
constexpr const char* kSmallUsers = GRAPHSTORE_TEST_DATA_DIR "/small_users.txt";
constexpr std::uint64_t kFakeEpoch = 0x1234abcd5678ef01ULL;

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::optional<std::string> field(const std::string& line, const std::string& key) {
    std::istringstream words(line);
    std::string word;
    while (words >> word) {
        if (word.rfind(key + "=", 0) == 0) {
            return word.substr(key.size() + 1);
        }
    }
    return std::nullopt;
}

long long msSince(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

bool waitFor(const std::function<bool()>& pred, std::chrono::milliseconds limit) {
    const auto deadline = Clock::now() + limit;
    while (Clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return pred();
}

Response ask(std::uint16_t port, const std::string& line) {
    auto opened = Connection::open(kHost, port);
    if (auto* error = std::get_if<ClientError>(&opened)) {
        return {-1, "", error->message};
    }
    auto answered = std::get<Connection>(opened).call(line);
    if (auto* error = std::get_if<ClientError>(&answered)) {
        return {-1, "", error->message};
    }
    return std::get<Response>(answered);
}

void loadStore(const std::string& path) {
    auto opened = DurableNetwork::open(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    std::unique_ptr<DurableNetwork> net = std::move(opened).value();
    Session session{path, *net, 0};
    LoadInput input;
    std::ostringstream out;
    std::ostringstream err;
    ASSERT_EQ(graphstore::cli::readLoadInput({"load", kSmallUsers}, input, err), 0) << err.str();
    ASSERT_EQ(graphstore::cli::storeLoad(session, input, out, err), 0) << err.str();
    ASSERT_TRUE(net->close().ok());
}

// A listening loopback socket the test drives by hand: it never accepts
// unless the test calls acceptOne, so the kernel completes connects into its
// backlog and nothing answers them, as with a stopped leader process.
class Listener {
public:
    Listener() {
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        ::listen(fd_, 8);
        socklen_t len = sizeof addr;
        ::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len);
        port_ = ntohs(addr.sin_port);
    }
    ~Listener() { closeListener(); }
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    std::uint16_t port() const { return port_; }
    int fd() const { return fd_; }
    void closeListener() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_ = -1;
    std::uint16_t port_ = 0;
};

// A scripted leader on a Listener: every accepted connection gets the
// greeting, its repl-follow request is read and script runs on it.
class FakeLeader {
public:
    using Script = std::function<void(int fd, const std::string& request)>;

    explicit FakeLeader(Script script) : script_(std::move(script)) {
        thread_ = std::thread([this] { serve(); });
    }
    ~FakeLeader() { stop(); }
    FakeLeader(const FakeLeader&) = delete;
    FakeLeader& operator=(const FakeLeader&) = delete;

    std::uint16_t port() const { return listener_.port(); }
    int subscriptions() const { return subscriptions_.load(); }
    // post: no more connections accepted and the serving thread joined; a
    //       connect of its own wakes the accept, which shutdown does not do
    //       on every OS
    void stop() {
        if (!stopping_.exchange(true)) {
            const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(listener_.port());
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            (void)::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
            ::close(fd);
        }
        if (thread_.joinable()) {
            thread_.join();
        }
    }

private:
    void serve() {
        while (!stopping_.load()) {
            const int fd = ::accept(listener_.fd(), nullptr, nullptr);
            if (fd < 0) {
                return;
            }
            std::string magic;
            std::string request;
            if (graphstore::server::readExact(fd, 4, -1, magic, 5000) == IoResult::Ok &&
                graphstore::server::sendAll(
                    fd, graphstore::server::encodeResponse({0, "graphstore_server protocol=1\n",
                                                            ""})) == IoResult::Ok &&
                graphstore::server::readFrame(fd, std::size_t{1} << 16, -1, request, 5000) ==
                    IoResult::Ok) {
                ++subscriptions_;
                script_(fd, request);
            }
            ::close(fd);
        }
    }

    Listener listener_;
    Script script_;
    std::atomic<bool> stopping_{false};
    std::atomic<int> subscriptions_{0};
    std::thread thread_;
};

void sendMessage(int fd, const std::string& message) {
    graphstore::server::sendAll(fd, graphstore::server::encodeResponse({0, message, ""}));
}

// One follower server over its own store.
class FollowerNode {
public:
    FollowerNode(const std::string& path, std::uint16_t leaderPort) {
        DurableOptions storeOptions;
        storeOptions.createIfMissing = false;
        auto opened = DurableNetwork::open(path, storeOptions);
        EXPECT_TRUE(opened.ok()) << opened.status().message();
        if (!opened.ok()) {
            return;
        }
        net_ = std::move(opened).value();
        session_ = std::make_unique<Session>(Session{path, *net_, 0});
        ServerOptions options;
        options.followHost = kHost;
        options.followPort = leaderPort;
        auto started = Server::start(*session_, options);
        EXPECT_TRUE(std::holds_alternative<std::unique_ptr<Server>>(started));
        if (!std::holds_alternative<std::unique_ptr<Server>>(started)) {
            return;
        }
        server_ = std::move(std::get<std::unique_ptr<Server>>(started));
        follower_ = std::make_unique<Follower>(*server_, path, kHost, leaderPort);
        server_->attachFollower(follower_.get());
        follower_->start();
        Server* server = server_.get();
        run_ = std::thread([server] { server->run(); });
    }
    ~FollowerNode() { stop(); }
    FollowerNode(const FollowerNode&) = delete;
    FollowerNode& operator=(const FollowerNode&) = delete;

    std::uint16_t port() const { return server_->port(); }
    std::string role() const { return ask(port(), "role").out; }

    // post: the server and the follower thread stopped, as graphstore_server
    //       does on SIGTERM, and the store closed
    void stop() {
        if (server_) {
            server_->stop();
        }
        if (run_.joinable()) {
            run_.join();
        }
        if (follower_) {
            follower_->stop();
        }
        follower_.reset();
        server_.reset();
        if (net_) {
            (void)net_->close();
        }
        net_.reset();
    }

private:
    std::unique_ptr<DurableNetwork> net_;
    std::unique_ptr<Session> session_;
    std::unique_ptr<Server> server_;
    std::unique_ptr<Follower> follower_;
    std::thread run_;
};

class FollowerEdges : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = (dir_.path() / "follower.gsdb").string();
        loadStore(path_);
    }

    ScratchDir dir_;
    std::string path_;
};

// F3: a leader whose kernel completes the connect but that never sends the
// greeting (a stopped process) does not hold the follower's stop: the
// follower server stops within one second.
TEST_F(FollowerEdges, StopReturnsWhileLeaderNeverGreets) {
    Listener silent;
    auto node = std::make_unique<FollowerNode>(path_, silent.port());
    ASSERT_FALSE(HasFailure());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto started = Clock::now();
    std::future<void> stopped = std::async(std::launch::async, [&] { node->stop(); });
    const bool prompt = stopped.wait_for(std::chrono::seconds(3)) == std::future_status::ready;
    if (!prompt) {
        // Resets the queued connection, so a follower stuck in its greeting
        // read ends and the test can finish.
        silent.closeListener();
    }
    stopped.get();
    EXPECT_TRUE(prompt) << "stop took over 3 s";
    EXPECT_LT(msSince(started), 1000);
}

// F3: the bounded open gives up after its timeout on a peer that never
// greets, and at once when its wake pipe turns readable.
TEST(BoundedOpen, TimesOutAndWakes) {
    Listener silent;
    auto started = Clock::now();
    auto timedOut = Connection::open(kHost, silent.port(), 300, -1);
    ASSERT_TRUE(std::holds_alternative<ClientError>(timedOut));
    EXPECT_TRUE(contains(std::get<ClientError>(timedOut).message, "no frame for 300 ms"))
        << std::get<ClientError>(timedOut).message;
    EXPECT_LT(msSince(started), 2000);

    std::array<int, 2> wake{-1, -1};
    ASSERT_EQ(::pipe(wake.data()), 0);
    std::thread waker([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const char byte = 'w';
        // gcc's warn_unused_result ignores a (void) cast, so check the write.
        const ssize_t wrote = ::write(wake[1], &byte, 1);
        EXPECT_EQ(wrote, 1);
    });
    started = Clock::now();
    auto woken = Connection::open(kHost, silent.port(), 60000, wake[0]);
    waker.join();
    ASSERT_TRUE(std::holds_alternative<ClientError>(woken));
    EXPECT_TRUE(contains(std::get<ClientError>(woken).message, "stopped while"))
        << std::get<ClientError>(woken).message;
    EXPECT_LT(msSince(started), 2000);
    ::close(wake[0]);
    ::close(wake[1]);
}

// F4: connected stays no after the subscribe until the leader's first frame
// arrives, and snapshot frames still in transfer do not set it; the first
// heartbeat sets connected=yes with the heartbeat's epoch.
TEST_F(FollowerEdges, ConnectedOnlyAfterFirstFrame) {
    std::atomic<bool> sendHeartbeat{false};
    FakeLeader leader([&](int fd, const std::string&) {
        sendMessage(fd, graphstore::server::encodeSnapshotBegin(5, 4096, kFakeEpoch));
        while (!sendHeartbeat.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        // The snapshot is abandoned; a heartbeat in the middle of one is
        // still a frame from this leader run.
        sendMessage(fd, graphstore::server::encodeHeartbeat(5, kFakeEpoch));
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    });
    FollowerNode node(path_, leader.port());
    ASSERT_FALSE(HasFailure());
    ASSERT_TRUE(waitFor([&] { return leader.subscriptions() == 1; }, std::chrono::seconds(10)));
    for (int i = 0; i < 5; ++i) {
        const std::string role = node.role();
        EXPECT_EQ(field(role, "connected"), std::optional<std::string>("no")) << role;
        EXPECT_EQ(field(role, "epoch"), std::optional<std::string>("-")) << role;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    sendHeartbeat = true;
    std::string role;
    EXPECT_TRUE(waitFor(
        [&] {
            role = node.role();
            return field(role, "connected") == std::optional<std::string>("yes");
        },
        std::chrono::seconds(5)))
        << role;
    EXPECT_EQ(field(role, "epoch"), std::optional<std::string>("1234abcd5678ef01")) << role;
    node.stop();
    leader.stop();
}

// The snapshot of a two-user store whose second user record carries id 7
// instead of 1, resealed: it passes the install's checks, replaces the data
// file and fails the reopen, which leaves the follower's handle broken.
std::string brokenSnapshot(const std::string& dir, graphstore::storage::Lsn& nextLsn) {
    constexpr const char* kMarked = "QQMARKEDQQ";
    auto opened = DurableStore::open(dir + "/source.gsdb");
    EXPECT_TRUE(opened.ok()) << opened.status().message();
    std::unique_ptr<DurableStore> source = std::move(opened).value();
    EXPECT_TRUE(source->addUser(UserRow{0, "Alpha", 1990, 10000, {}}).ok());
    EXPECT_TRUE(source->addUser(UserRow{1, kMarked, 1999, 77777, {}}).ok());
    auto snapshot = source->snapshotData();
    EXPECT_TRUE(snapshot.ok()) << snapshot.status().message();
    EXPECT_TRUE(source->close().ok());
    std::string bytes = snapshot.value().bytes;
    nextLsn = snapshot.value().nextLsn;
    const std::size_t name = bytes.find(kMarked);
    EXPECT_NE(name, std::string::npos);
    const std::size_t record = name - graphstore::storage::kUserRecordFixedBytes;
    bytes[record] = 7;
    const std::size_t page = record / graphstore::storage::kPageSize * graphstore::storage::kPageSize;
    graphstore::storage::sealChecksum(graphstore::storage::PageSpan(
        reinterpret_cast<std::byte*>(bytes.data() + page), graphstore::storage::kPageSize));
    return bytes;
}

// F2: after an install leaves the handle broken, every query is answered
// with code 4 and the cause instead of an empty graph, the role line shows
// broken=yes, and the follower subscribes no more.
TEST_F(FollowerEdges, BrokenFollowerAnswersCauseAndStopsSubscribing) {
    graphstore::storage::Lsn nextLsn = 0;
    const std::string bad = brokenSnapshot(dir_.path().string(), nextLsn);
    ASSERT_FALSE(HasFailure());
    FakeLeader leader([&](int fd, const std::string&) {
        sendMessage(fd, graphstore::server::encodeSnapshotBegin(nextLsn, bad.size(), kFakeEpoch));
        sendMessage(fd, graphstore::server::encodeSnapshotChunk(bad));
        sendMessage(fd, graphstore::server::encodeSnapshotEnd(graphstore::storage::crc32(
            std::as_bytes(std::span(bad.data(), bad.size())))));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    });
    FollowerNode node(path_, leader.port());
    ASSERT_FALSE(HasFailure());
    std::string role;
    ASSERT_TRUE(waitFor(
        [&] {
            role = node.role();
            return field(role, "broken") == std::optional<std::string>("yes");
        },
        std::chrono::seconds(10)))
        << role;
    for (const std::string line : {"stats", "user 0", "friends 0", "path 0 1", "groups"}) {
        const Response answer = ask(node.port(), line);
        EXPECT_EQ(answer.code, graphstore::cli::kExitStore) << line << ": " << answer.out;
        EXPECT_TRUE(answer.out.empty()) << line << ": " << answer.out;
        EXPECT_TRUE(contains(answer.err, "reopen the store")) << line << ": " << answer.err;
    }
    // Three reconnect intervals: a follower that still subscribed would have
    // been accepted again by now.
    std::this_thread::sleep_for(
        std::chrono::milliseconds(3 * graphstore::server::kReplReconnectMs + 500));
    EXPECT_EQ(leader.subscriptions(), 1);
    role = node.role();
    EXPECT_EQ(field(role, "connected"), std::optional<std::string>("no")) << role;
    EXPECT_EQ(field(role, "broken"), std::optional<std::string>("yes")) << role;
    node.stop();
    leader.stop();
}

// post: how many times part occurs in text
std::size_t countOf(const std::string& text, const std::string& part) {
    std::size_t count = 0;
    for (std::size_t at = text.find(part); at != std::string::npos;
         at = text.find(part, at + part.size())) {
        ++count;
    }
    return count;
}

// T4: a follower whose snapshot file cannot be opened (a directory stands at
// <store>.repl-snapshot) says so once on stderr, naming the file, and waits
// 1, 2, then 4 s between the subscriptions that fail, so a leader sees about
// four subscriptions in 8 s, not one a second.
TEST_F(FollowerEdges, UnopenableSnapshotBacksOffAndReportsOnce) {
    const std::string snapshot = path_ + ".repl-snapshot";
    ASSERT_TRUE(std::filesystem::create_directory(snapshot));
    FakeLeader leader([&](int fd, const std::string&) {
        sendMessage(fd, graphstore::server::encodeSnapshotBegin(5, 4096, kFakeEpoch));
        sendMessage(fd, graphstore::server::encodeSnapshotChunk(std::string(4096, 'x')));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    });
    ::testing::internal::CaptureStderr();
    auto node = std::make_unique<FollowerNode>(path_, leader.port());
    std::this_thread::sleep_for(std::chrono::milliseconds(8000));
    const int subscriptions = leader.subscriptions();
    const std::string role = node->role();
    node->stop();
    leader.stop();
    const std::string err = ::testing::internal::GetCapturedStderr();
    EXPECT_GE(subscriptions, 3) << err;
    EXPECT_LE(subscriptions, 5) << err;
    EXPECT_EQ(countOf(err, "cannot open " + snapshot + " for the snapshot"), 1u) << err;
    EXPECT_EQ(countOf(err, "outside a snapshot"), 0u) << err;
    EXPECT_EQ(field(role, "broken"), std::optional<std::string>("no")) << role;
}

// A copy of the follower's store as a leader store with one more user; the
// shipped batch from the follower's next LSN holds that user's records and
// spans count LSNs.
std::string extraUserBatch(const std::string& followerPath, const std::string& leaderPath,
                           std::uint32_t& count) {
    for (const std::string suffix : {"", ".wal", ".idx"}) {
        if (std::filesystem::exists(followerPath + suffix)) {
            std::filesystem::copy_file(followerPath + suffix, leaderPath + suffix);
        }
    }
    auto opened = DurableStore::open(leaderPath);
    EXPECT_TRUE(opened.ok()) << opened.status().message();
    if (!opened.ok()) {
        return {};
    }
    std::unique_ptr<DurableStore> leader = std::move(opened).value();
    const graphstore::storage::Lsn from = leader->nextLsn();
    EXPECT_TRUE(leader->addUser(UserRow{9, "Extra", 1990, 10009, {}}).ok());
    auto shipped = leader->shipRecords(from, std::size_t{1} << 30);
    EXPECT_TRUE(shipped.ok()) << shipped.status().message();
    EXPECT_TRUE(leader->close().ok());
    if (!shipped.ok()) {
        return {};
    }
    count = static_cast<std::uint32_t>(shipped.value().next - from);
    EXPECT_GT(count, 0u);
    return shipped.value().bytes;
}

// T11: the subscription ends with the failure line when a batch announces
// another number of records than it appended, and stays open when the
// numbers agree; announced is the count the leader sends for the batch.
class BatchCount : public FollowerEdges {
protected:
    struct Outcome {
        bool closedEarly = false;
        std::string role;
        std::string err;
    };

    Outcome run(std::int64_t announcedDelta) {
        std::uint32_t count = 0;
        const std::string bytes =
            extraUserBatch(path_, (dir_.path() / "leader.gsdb").string(), count);
        Outcome outcome;
        if (bytes.empty()) {
            ADD_FAILURE() << "no batch to ship";
            return outcome;
        }
        const auto announced = static_cast<std::uint32_t>(count + announcedDelta);
        std::atomic<bool> closedEarly{false};
        FakeLeader leader([&](int fd, const std::string&) {
            if (served_++ > 0) {
                return;
            }
            sendMessage(fd, graphstore::server::encodeRecords(announced, bytes));
            // A follower that ends the subscription closes the socket, which
            // reads as end of stream here within the wait.
            pollfd p{fd, POLLIN, 0};
            char byte = 0;
            if (::poll(&p, 1, 1500) > 0 && ::recv(fd, &byte, 1, 0) <= 0) {
                closedEarly = true;
            }
        });
        ::testing::internal::CaptureStderr();
        auto node = std::make_unique<FollowerNode>(path_, leader.port());
        EXPECT_TRUE(waitFor([&] { return leader.subscriptions() >= 1; }, std::chrono::seconds(10)));
        std::this_thread::sleep_for(std::chrono::milliseconds(1700));
        outcome.role = node->role();
        node->stop();
        leader.stop();
        outcome.err = ::testing::internal::GetCapturedStderr();
        outcome.closedEarly = closedEarly.load();
        return outcome;
    }

    std::atomic<int> served_{0};
};

TEST_F(BatchCount, CountAboveRecordsEndsSubscription) {
    const Outcome outcome = run(1);
    ASSERT_FALSE(HasFailure());
    EXPECT_TRUE(outcome.closedEarly) << outcome.err;
    EXPECT_EQ(countOf(outcome.err, "records and held"), 1u) << outcome.err;
    EXPECT_EQ(field(outcome.role, "broken"), std::optional<std::string>("no")) << outcome.role;
}

TEST_F(BatchCount, MatchingCountKeepsSubscription) {
    const Outcome outcome = run(0);
    ASSERT_FALSE(HasFailure());
    EXPECT_FALSE(outcome.closedEarly) << outcome.err;
    EXPECT_EQ(countOf(outcome.err, "records and held"), 0u) << outcome.err;
}

// One leader server over a store whose data file is above 4 MiB.
class SnapshotSlot : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = (dir_.path() / "leader.gsdb").string();
        auto opened = DurableStore::open(path_);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        std::unique_ptr<DurableStore> store = std::move(opened).value();
        std::vector<UserRow> rows;
        for (std::uint64_t id = 0; id < 1200; ++id) {
            rows.push_back(UserRow{id, std::string(3000, static_cast<char>('a' + id % 26)), 1990,
                                   10000 + id, {}});
        }
        ASSERT_TRUE(store->replaceAll(rows).ok());
        ASSERT_TRUE(store->close().ok());
        DurableOptions storeOptions;
        storeOptions.createIfMissing = false;
        auto net = DurableNetwork::open(path_, storeOptions);
        ASSERT_TRUE(net.ok()) << net.status().message();
        net_ = std::move(net).value();
        session_ = std::make_unique<Session>(Session{path_, *net_, 0});
        ServerOptions options;
        options.leader = true;
        options.maxConnections = 4;
        auto started = Server::start(*session_, options);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<Server>>(started));
        server_ = std::move(std::get<std::unique_ptr<Server>>(started));
        Server* server = server_.get();
        run_ = std::thread([server] { server->run(); });
    }

    void TearDown() override {
        for (const int fd : raw_) {
            if (fd >= 0) {
                ::close(fd);
            }
        }
        if (server_) {
            server_->stop();
        }
        if (run_.joinable()) {
            run_.join();
        }
        server_.reset();
        if (net_) {
            (void)net_->close();
        }
    }

    // post: a socket past the greeting that sent request; with small, the
    //       smallest receive buffer
    int subscribe(bool small, const std::string& request = "repl-follow - 1") {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        raw_.push_back(fd);
        if (small) {
            int smallest = 1;
            ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &smallest, sizeof smallest);
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(server_->port());
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        EXPECT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
        EXPECT_EQ(graphstore::server::sendAll(fd, "GSP1"), IoResult::Ok);
        std::string greeting;
        EXPECT_EQ(graphstore::server::readFrame(fd, std::size_t{1} << 20, -1, greeting, 5000),
                  IoResult::Ok);
        EXPECT_EQ(graphstore::server::sendAll(
                      fd, graphstore::server::encodeRequest(request)),
                  IoResult::Ok);
        return fd;
    }

    // post: the kind byte of the next stream frame on fd within timeoutMs;
    //       -1 when none arrived
    int nextKind(int fd, int timeoutMs) {
        std::string frame;
        if (graphstore::server::readFrame(fd, std::size_t{1} << 28, -1, frame, timeoutMs) !=
            IoResult::Ok) {
            return -1;
        }
        const auto decoded = graphstore::server::decodeResponse(frame);
        if (!decoded || decoded->out.empty()) {
            return -1;
        }
        return static_cast<unsigned char>(decoded->out[0]);
    }

    ScratchDir dir_;
    std::string path_;
    std::unique_ptr<DurableNetwork> net_;
    std::unique_ptr<Session> session_;
    std::unique_ptr<Server> server_;
    std::thread run_;
    std::vector<int> raw_;
};

// F8: while one stream holds the leader's one snapshot copy (its follower
// stopped reading mid-snapshot), a second follower that needs a snapshot
// gets no frame; once the first follower goes away, the second gets its
// SnapshotBegin.
TEST_F(SnapshotSlot, OneSnapshotCopyAtATime) {
    const int stuck = subscribe(true);
    ASSERT_EQ(nextKind(stuck, 5000), 2);
    // Lets the first stream fill the socket buffers and block in its send.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int waiting = subscribe(false);
    EXPECT_EQ(nextKind(waiting, 1500), -1) << "a second snapshot started while one was in flight";
    ::close(stuck);
    raw_[0] = -1;
    EXPECT_EQ(nextKind(waiting, 10000), 2);
}

// T10: a leader streams to a repl-follow request whose first word follows a
// space or whose words are split by a carriage return, as answer() splits
// them, rather than answering that it is not a leader.
TEST_F(SnapshotSlot, LeaderStreamsRequestSplitLikeAnswer) {
    for (const std::string request : {" repl-follow - 1", "repl-follow\r- 1"}) {
        const int fd = subscribe(false, request);
        EXPECT_EQ(nextKind(fd, 5000), 2) << "request '" << request << "'";
        // Frees the one snapshot copy for the next request.
        ::close(fd);
        raw_.back() = -1;
    }
}

}  // namespace
