#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "client.h"
#include "commands.h"
#include "db/durable_network.h"
#include "m11_support.h"
#include "protocol.h"
#include "replication.h"
#include "server.h"
#include "storage/durable_store.h"
#include "storage/user_store.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::cli::LoadInput;
using graphstore::cli::Session;
using graphstore::server::ClientError;
using graphstore::server::Connection;
using graphstore::server::Follower;
using graphstore::server::Response;
using graphstore::server::Server;
using graphstore::server::ServerOptions;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::UserRow;
using graphstore::test::m11::ScratchDir;
using Clock = std::chrono::steady_clock;

namespace fs = std::filesystem;

constexpr const char* kHost = "127.0.0.1";
constexpr auto kWait = std::chrono::seconds(20);

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// post: the value of the key=value word key in line, nothing when absent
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

std::optional<std::uint64_t> numberField(const std::string& line, const std::string& key) {
    const std::optional<std::string> text = field(line, key);
    if (!text || text->empty() || text->find_first_not_of("0123456789") != std::string::npos) {
        return std::nullopt;
    }
    return std::stoull(*text);
}

// A Connection, retried while the server answers busy or is not yet up;
// nothing after kWait.
std::optional<Connection> connectWhenFree(std::uint16_t port) {
    const auto deadline = Clock::now() + kWait;
    std::string last;
    while (Clock::now() < deadline) {
        auto opened = Connection::open(kHost, port);
        if (auto* connection = std::get_if<Connection>(&opened)) {
            return std::move(*connection);
        }
        last = std::get<ClientError>(opened).message;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ADD_FAILURE() << "Connection::open to port " << port << " failed for 20 s: " << last;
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

// One request on a fresh connection.
Response ask(std::uint16_t port, const std::string& line) {
    std::optional<Connection> connection = connectWhenFree(port);
    if (!connection) {
        return {-1, "", "no connection"};
    }
    return callLine(*connection, line);
}

// post: pred true within limit, polled every 20 ms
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

// post: a loopback port that was free a moment ago
std::uint16_t freePort() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    EXPECT_GE(fd, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = 0;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    EXPECT_EQ(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
    socklen_t len = sizeof addr;
    EXPECT_EQ(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len), 0);
    ::close(fd);
    return ntohs(addr.sin_port);
}

// post: a store at path created by the load path from users file file
void loadStore(const std::string& path, const std::string& file) {
    auto opened = DurableNetwork::open(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    std::unique_ptr<DurableNetwork> net = std::move(opened).value();
    Session session{path, *net, 0};
    LoadInput input;
    std::ostringstream out;
    std::ostringstream err;
    ASSERT_EQ(graphstore::cli::readLoadInput({"load", file}, input, err), 0) << err.str();
    ASSERT_EQ(graphstore::cli::storeLoad(session, input, out, err), 0) << err.str();
    ASSERT_TRUE(net->close().ok());
}

// One server over one store: a leader, a follower or a plain server.
struct Node {
    std::string path;
    std::unique_ptr<DurableNetwork> net;
    std::unique_ptr<Session> session;
    std::unique_ptr<Server> server;
    std::unique_ptr<Follower> follower;
    std::thread run;

    std::uint16_t port() const { return server->port(); }
};

void startNode(Node& node, const ServerOptions& options) {
    DurableOptions storeOptions;
    storeOptions.createIfMissing = false;
    auto opened = DurableNetwork::open(node.path, storeOptions);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    node.net = std::move(opened).value();
    node.session = std::make_unique<Session>(Session{node.path, *node.net, 0});
    auto started = Server::start(*node.session, options);
    if (auto* error = std::get_if<std::string>(&started)) {
        FAIL() << "Server::start: " << *error;
    }
    node.server = std::move(std::get<std::unique_ptr<Server>>(started));
    ASSERT_NE(node.server, nullptr);
    if (!options.followHost.empty()) {
        node.follower = std::make_unique<Follower>(*node.server, node.path, options.followHost,
                                                   options.followPort);
        node.server->attachFollower(node.follower.get());
        node.follower->start();
    }
    Server* server = node.server.get();
    node.run = std::thread([server] { server->run(); });
}

void stopNode(Node& node) {
    if (node.server) {
        node.server->stop();
    }
    if (node.run.joinable()) {
        node.run.join();
    }
    if (node.follower) {
        node.follower->stop();
    }
    node.follower.reset();
    node.server.reset();
    if (node.net) {
        (void)node.net->close();
    }
    node.net.reset();
    node.session.reset();
}

// A leader and a follower store in one scratch dir, both created by the load
// path from tests/data/small_users.txt (9 users; 0-1 and 0-2 are friends,
// 0-5 are not). TearDown stops the follower, then the leader.
class ReplServer : public ::testing::Test {
protected:
    void SetUp() override {
        leader_.path = (dir_.path() / "leader.gsdb").string();
        follower_.path = (dir_.path() / "follower.gsdb").string();
    }

    void TearDown() override {
        stopNode(follower_);
        stopNode(leader_);
        if (raw_ >= 0) {
            ::close(raw_);
        }
    }

    void loadBoth() {
        loadStore(leader_.path, kSmallUsers);
        loadStore(follower_.path, kSmallUsers);
    }

    void startLeader(std::uint16_t port = 0, std::size_t maxConnections = 2,
                     int sendTimeoutMs = graphstore::server::kReplSendTimeoutMs) {
        ServerOptions options;
        options.port = port;
        options.maxConnections = maxConnections;
        options.leader = true;
        options.replSendTimeoutMs = sendTimeoutMs;
        startNode(leader_, options);
        if (!HasFatalFailure()) {
            leaderPort_ = leader_.port();
        }
    }

    void startFollower(std::uint16_t leaderPort) {
        ServerOptions options;
        options.followHost = kHost;
        options.followPort = leaderPort;
        startNode(follower_, options);
    }

    std::string role(const Node& node) {
        const Response answer = ask(node.port(), "role");
        return answer.code == 0 ? answer.out : "code " + std::to_string(answer.code) + " " +
                                                   answer.out + answer.err;
    }

    // post: the follower's role applied_lsn equals the leader's role next_lsn
    //       minus 1 within kWait; the last role lines are kept for messages
    bool waitLevel() {
        return waitFor(
            [&] {
                lastLeaderRole_ = role(leader_);
                lastFollowerRole_ = role(follower_);
                const auto next = numberField(lastLeaderRole_, "next_lsn");
                const auto applied = numberField(lastFollowerRole_, "applied_lsn");
                return next && applied && *next >= 1 && *applied == *next - 1;
            },
            kWait);
    }

    std::string levelMessage() const {
        return "leader role: " + lastLeaderRole_ + "\nfollower role: " + lastFollowerRole_;
    }

    void write(const std::string& line) {
        const Response answer = ask(leaderPort_, line);
        ASSERT_EQ(answer.code, 0) << line << ": " << answer.out << answer.err;
    }

    std::uint64_t usersOf(const Node& node) {
        const Response stats = ask(node.port(), "stats");
        EXPECT_EQ(stats.code, 0) << stats.err;
        return numberField(stats.out, "users").value_or(0);
    }

    // post: the same stats users count and the same friends answer for
    //       every user on both servers
    void expectSameFriends() {
        const std::uint64_t users = usersOf(leader_);
        EXPECT_GT(users, 0u);
        EXPECT_EQ(usersOf(follower_), users);
        for (std::uint64_t id = 0; id < users; ++id) {
            const std::string line = "friends " + std::to_string(id);
            const Response lead = ask(leader_.port(), line);
            const Response follow = ask(follower_.port(), line);
            EXPECT_EQ(lead.code, 0) << line << ": " << lead.err;
            EXPECT_EQ(follow.code, lead.code) << line << ": " << follow.err;
            EXPECT_EQ(follow.out, lead.out) << line;
        }
    }

    std::uint64_t followerSnapshots() {
        return numberField(role(follower_), "snapshots").value_or(999);
    }

    // post: a store at the leader path whose data file exceeds 4 MiB: 1200
    //       users with 3000-byte names, one record page each
    void seedLargeLeader() {
        auto opened = DurableStore::open(leader_.path);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        std::unique_ptr<DurableStore> store = std::move(opened).value();
        std::vector<UserRow> rows;
        for (std::uint64_t id = 0; id < 1200; ++id) {
            rows.push_back(UserRow{id, std::string(3000, static_cast<char>('a' + id % 26)),
                                   1990, 10000 + id, {}});
        }
        ASSERT_TRUE(store->replaceAll(rows).ok());
        ASSERT_TRUE(store->close().ok());
        ASSERT_GT(fs::file_size(leader_.path), 4u * 1024 * 1024);
    }

    // post: raw_ is a socket with the smallest receive buffer, connected to
    //       the leader, past the greeting, that has sent 'repl-follow - 1'
    void rawSubscribe() {
        raw_ = ::socket(AF_INET, SOCK_STREAM, 0);
        ASSERT_GE(raw_, 0);
        int smallest = 1;
        ASSERT_EQ(::setsockopt(raw_, SOL_SOCKET, SO_RCVBUF, &smallest, sizeof smallest), 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(leaderPort_);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ASSERT_EQ(::connect(raw_, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
        const std::string magic(graphstore::server::kMagic.begin(),
                                graphstore::server::kMagic.end());
        ASSERT_EQ(graphstore::server::sendAll(raw_, magic), graphstore::server::IoResult::Ok);
        std::string greeting;
        ASSERT_EQ(graphstore::server::readFrame(raw_, std::size_t{1} << 20, -1, greeting, 5000),
                  graphstore::server::IoResult::Ok);
        const auto decoded = graphstore::server::decodeResponse(greeting);
        ASSERT_TRUE(decoded.has_value());
        ASSERT_EQ(decoded->code, 0) << decoded->err;
        ASSERT_EQ(graphstore::server::sendAll(raw_,
                                              graphstore::server::encodeRequest("repl-follow - 1")),
                  graphstore::server::IoResult::Ok);
    }

    static constexpr const char* kSmallUsers = GRAPHSTORE_TEST_DATA_DIR "/small_users.txt";

    ScratchDir dir_;
    Node leader_;
    Node follower_;
    std::uint16_t leaderPort_ = 0;
    std::string lastLeaderRole_;
    std::string lastFollowerRole_;
    int raw_ = -1;
};

// The twenty writes of S1: users 9..18, then friendships (9+i, i), i 0..9.
std::vector<std::string> twentyWrites() {
    std::vector<std::string> lines;
    for (int i = 0; i < 10; ++i) {
        lines.push_back("add-user Repl User" + std::to_string(i) + " 1990 " +
                        std::to_string(20000 + i));
    }
    for (int i = 0; i < 10; ++i) {
        lines.push_back("add-friend " + std::to_string(9 + i) + " " + std::to_string(i));
    }
    return lines;
}

// M-003-S1-dpvz normal: twenty writes through a --leader server appear on
// the follower once its role applied_lsn equals the leader's next_lsn minus
// 1, and friends answers match on both servers for every user.
TEST_F(ReplServer, TwentyWritesReachFollower_M_003_S1_dpvz) {
    loadBoth();
    startLeader();
    ASSERT_FALSE(HasFatalFailure());
    startFollower(leaderPort_);
    ASSERT_FALSE(HasFatalFailure());
    for (const std::string& line : twentyWrites()) {
        write(line);
    }
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitLevel()) << levelMessage();
    EXPECT_EQ(usersOf(leader_), 19u);
    expectSameFriends();
}

// M-003-S2-dpvz normal: a follower stopped while the leader takes writes
// catches up after its restart by streaming, with snapshots=0 in that run.
TEST_F(ReplServer, RestartedFollowerCatchesUpByStreaming_M_003_S2_dpvz) {
    loadBoth();
    startLeader();
    ASSERT_FALSE(HasFatalFailure());
    startFollower(leaderPort_);
    ASSERT_FALSE(HasFatalFailure());
    write("add-user First Write 1990 20000");
    ASSERT_TRUE(waitLevel()) << levelMessage();

    stopNode(follower_);
    write("add-user Missed One 1991 20001");
    write("add-user Missed Two 1992 20002");
    write("add-friend 10 11");
    write("remove-friend 0 1");
    ASSERT_FALSE(HasFatalFailure());

    startFollower(leaderPort_);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitLevel()) << levelMessage();
    const std::string followerRole = role(follower_);
    EXPECT_EQ(field(followerRole, "snapshots"), std::optional<std::string>("0")) << followerRole;
    expectSameFriends();
}

// M-003-S4-dpvz edge: the leader restarts with a new epoch; the follower
// installs exactly one snapshot and matches the leader.
TEST_F(ReplServer, LeaderRestartInstallsOneSnapshot_M_003_S4_dpvz) {
    loadBoth();
    startLeader();
    ASSERT_FALSE(HasFatalFailure());
    startFollower(leaderPort_);
    ASSERT_FALSE(HasFatalFailure());
    write("add-user Before Restart 1990 20000");
    ASSERT_TRUE(waitLevel()) << levelMessage();
    const std::uint64_t before = followerSnapshots();

    const std::uint16_t port = leaderPort_;
    stopNode(leader_);
    startLeader(port);
    ASSERT_FALSE(HasFatalFailure());
    write("add-user After Restart 1991 20001");
    write("add-friend 9 10");
    ASSERT_TRUE(waitLevel()) << levelMessage();
    write("add-friend 0 5");
    ASSERT_TRUE(waitLevel()) << levelMessage();
    EXPECT_EQ(followerSnapshots(), before + 1) << role(follower_);
    expectSameFriends();
}

// M-003-S4-dpvz edge: the leader checkpoints past the stopped follower's
// next LSN; the restarted follower installs exactly one snapshot and matches
// the leader.
TEST_F(ReplServer, CheckpointPastFollowerInstallsOneSnapshot_M_003_S4_dpvz) {
    loadBoth();
    startLeader();
    ASSERT_FALSE(HasFatalFailure());
    startFollower(leaderPort_);
    ASSERT_FALSE(HasFatalFailure());
    write("add-user Before Stop 1990 20000");
    ASSERT_TRUE(waitLevel()) << levelMessage();

    stopNode(follower_);
    write("add-user While Stopped 1991 20001");
    write("add-friend 9 10");
    write("checkpoint");
    ASSERT_FALSE(HasFatalFailure());

    startFollower(leaderPort_);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitLevel()) << levelMessage();
    write("add-friend 0 5");
    ASSERT_TRUE(waitLevel()) << levelMessage();
    const std::string followerRole = role(follower_);
    EXPECT_EQ(field(followerRole, "snapshots"), std::optional<std::string>("1")) << followerRole;
    expectSameFriends();
}

// M-003-S6-dpvz error: add-user, add-friend, remove-friend, begin, commit and
// rollback sent to the follower each get code 2 with the read-only follower
// line, and the follower store is unchanged.
TEST_F(ReplServer, FollowerRefusesWrites_M_003_S6_dpvz) {
    loadBoth();
    startLeader();
    ASSERT_FALSE(HasFatalFailure());
    startFollower(leaderPort_);
    ASSERT_FALSE(HasFatalFailure());
    write("add-user Leader Write 1990 20000");
    ASSERT_TRUE(waitLevel()) << levelMessage();

    const Response statsBefore = ask(follower_.port(), "stats");
    ASSERT_EQ(statsBefore.code, 0) << statsBefore.err;
    std::vector<std::string> friendsBefore;
    for (int id = 0; id < 10; ++id) {
        friendsBefore.push_back(ask(follower_.port(), "friends " + std::to_string(id)).out);
    }

    const std::string refusal =
        "refused: this server is a read-only follower of 127.0.0.1:" + std::to_string(leaderPort_);
    for (const std::string line :
         {"add-user Zed Quill 1990 90210", "add-friend 0 5", "remove-friend 0 1", "begin",
          "commit", "rollback"}) {
        const Response answer = ask(follower_.port(), line);
        EXPECT_EQ(answer.code, 2) << line << ": " << answer.out << answer.err;
        EXPECT_TRUE(contains(answer.err, refusal)) << line << ": " << answer.err;
    }

    const Response statsAfter = ask(follower_.port(), "stats");
    EXPECT_EQ(field(statsAfter.out, "users"), field(statsBefore.out, "users"));
    EXPECT_EQ(field(statsAfter.out, "friend_records"), field(statsBefore.out, "friend_records"));
    for (int id = 0; id < 10; ++id) {
        EXPECT_EQ(ask(follower_.port(), "friends " + std::to_string(id)).out,
                  friendsBefore[static_cast<std::size_t>(id)])
            << "friends " << id;
    }
    expectSameFriends();
}

// M-003-S7-dpvz error: repl-follow sent to a server without --leader gets
// code 2 'repl-follow: this server is not a leader'.
TEST_F(ReplServer, ReplFollowToNonLeaderRefused_M_003_S7_dpvz) {
    loadStore(leader_.path, kSmallUsers);
    ASSERT_FALSE(HasFatalFailure());
    startNode(leader_, ServerOptions{});
    ASSERT_FALSE(HasFatalFailure());
    const Response answer = ask(leader_.port(), "repl-follow - 1");
    EXPECT_EQ(answer.code, 2) << answer.out << answer.err;
    EXPECT_TRUE(contains(answer.err, "repl-follow: this server is not a leader")) << answer.err;
}

// M-003-S7-dpvz error: a follower whose leader is down reports connected=no
// and catches up after the leader starts.
TEST_F(ReplServer, FollowerWaitsForDownLeader_M_003_S7_dpvz) {
    loadBoth();
    const std::uint16_t port = freePort();
    startFollower(port);
    ASSERT_FALSE(HasFatalFailure());
    std::string down;
    EXPECT_TRUE(waitFor(
        [&] {
            down = role(follower_);
            return field(down, "connected") == std::optional<std::string>("no");
        },
        kWait))
        << down;

    startLeader(port);
    ASSERT_FALSE(HasFatalFailure());
    write("add-user Late Leader 1990 20000");
    write("add-friend 9 0");
    ASSERT_TRUE(waitLevel()) << levelMessage();
    const std::string up = role(follower_);
    EXPECT_EQ(field(up, "connected"), std::optional<std::string>("yes")) << up;
    expectSameFriends();
}

// M-003-S7-dpvz error: a raw socket that sends repl-follow to a leader with
// maxConnections 1 and replSendTimeoutMs 500 and then never reads is
// dropped, so a new connection is served within 5 s.
TEST_F(ReplServer, StuckFollowerStreamIsDropped_M_003_S7_dpvz) {
    seedLargeLeader();
    ASSERT_FALSE(HasFatalFailure());
    startLeader(0, 1, 500);
    ASSERT_FALSE(HasFatalFailure());
    rawSubscribe();
    ASSERT_FALSE(HasFatalFailure());

    std::string last;
    const bool served = waitFor(
        [&] {
            auto opened = Connection::open(kHost, leaderPort_);
            if (auto* error = std::get_if<ClientError>(&opened)) {
                last = error->message;
                return false;
            }
            const Response stats = callLine(std::get<Connection>(opened), "stats");
            last = stats.out + stats.err;
            return stats.code == 0;
        },
        std::chrono::milliseconds(5000));
    EXPECT_TRUE(served) << "no new connection served within 5 s: " << last;
}

// M-003-S7-dpvz error: Server::stop on a leader returns within 1 s while a
// follower connection that stopped reading is connected, without waiting for
// the send timeout (30000 ms here).
TEST_F(ReplServer, StopReturnsWhileFollowerStuck_M_003_S7_dpvz) {
    seedLargeLeader();
    ASSERT_FALSE(HasFatalFailure());
    startLeader(0, 1);
    ASSERT_FALSE(HasFatalFailure());
    rawSubscribe();
    ASSERT_FALSE(HasFatalFailure());

    // The first stream frame, SnapshotBegin (kind byte 2), shows the leader
    // is streaming; the socket reads nothing after it.
    std::string first;
    ASSERT_EQ(graphstore::server::readFrame(raw_, std::size_t{1} << 28, -1, first, 5000),
              graphstore::server::IoResult::Ok);
    const auto decoded = graphstore::server::decodeResponse(first);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->code, 0) << decoded->out << decoded->err;
    ASSERT_FALSE(decoded->out.empty());
    EXPECT_EQ(static_cast<unsigned char>(decoded->out[0]), 2u);
    // Lets the leader fill the socket buffers and block in its send.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const auto started = Clock::now();
    leader_.server->stop();
    leader_.run.join();
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started);
    EXPECT_LT(took.count(), 1000) << "Server::stop and run took " << took.count() << " ms";
}

// M-003-S9-dpvz keep: a committed transaction on a leader reaches the
// follower as one group: the follower's applied_lsn and stats move from the
// state before the commit to the state after it with nothing in between.
TEST_F(ReplServer, CommittedTransactionReachesFollowerAsOneGroup_M_003_S9_dpvz) {
    loadBoth();
    startLeader(0, 4);
    ASSERT_FALSE(HasFatalFailure());
    startFollower(leaderPort_);
    ASSERT_FALSE(HasFatalFailure());
    write("add-user Before Txn 1990 20000");
    ASSERT_TRUE(waitLevel()) << levelMessage();
    const std::uint64_t nextBefore = numberField(role(leader_), "next_lsn").value_or(0);
    const Response statsBefore = ask(follower_.port(), "stats");
    const std::string before = field(statsBefore.out, "users").value_or("?") + "/" +
                               field(statsBefore.out, "friend_records").value_or("?");
    // 10 users before; the transaction adds 30 users and both directions of
    // one friendship.
    const std::string after =
        "40/" + std::to_string(numberField(statsBefore.out, "friend_records").value_or(0) + 2);

    // 30 users of 2500-byte names and one friendship: more pages than one
    // record of 24 images holds, so the group spans several records.
    std::optional<Connection> txn = connectWhenFree(leaderPort_);
    ASSERT_TRUE(txn.has_value());
    ASSERT_EQ(callLine(*txn, "begin").code, 0);
    for (int i = 0; i < 30; ++i) {
        const Response queued = callLine(
            *txn, "add-user " + std::string(2500, static_cast<char>('a' + i % 26)) + " 1990 " +
                      std::to_string(30000 + i));
        ASSERT_EQ(queued.code, 0) << queued.err;
    }
    ASSERT_EQ(callLine(*txn, "add-friend 10 11").code, 0);
    const Response committed = callLine(*txn, "commit");
    ASSERT_EQ(committed.code, 0) << committed.err;
    EXPECT_EQ(committed.out, "committed changes=31\n");
    const std::uint64_t nextAfter = numberField(role(leader_), "next_lsn").value_or(0);
    ASSERT_GE(nextAfter, nextBefore + 2) << "the transaction is not several records";

    std::vector<std::string> seen;
    const bool level = waitFor(
        [&] {
            const Response stats = ask(follower_.port(), "stats");
            const std::string state = field(stats.out, "users").value_or("?") + "/" +
                                      field(stats.out, "friend_records").value_or("?");
            const auto applied = numberField(role(follower_), "applied_lsn");
            seen.push_back(state + " applied_lsn=" +
                           (applied ? std::to_string(*applied) : std::string("?")));
            if (applied && *applied != nextBefore - 1 && *applied != nextAfter - 1) {
                ADD_FAILURE() << "follower applied_lsn " << *applied << " inside the group";
            }
            if (state != before && state != after) {
                ADD_FAILURE() << "follower stats " << state << " is neither " << before
                              << " nor " << after;
            }
            return applied && *applied == nextAfter - 1;
        },
        kWait);
    EXPECT_TRUE(level) << "last seen: " << (seen.empty() ? std::string() : seen.back());
    expectSameFriends();
}

}  // namespace
