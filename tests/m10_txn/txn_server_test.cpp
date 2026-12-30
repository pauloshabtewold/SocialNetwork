#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>

#include "client.h"
#include "commands.h"
#include "db/durable_network.h"
#include "m10_support.h"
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
using graphstore::test::m10::ScratchDir;
using Clock = std::chrono::steady_clock;

constexpr const char* kHost = "127.0.0.1";
constexpr auto kWait = std::chrono::seconds(10);

bool startsWith(const std::string& text, const std::string& prefix) {
    return text.rfind(prefix, 0) == 0;
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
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

// A store of two users, Ann Lee (id 0) and Bo Rand (id 1), and a Server over
// it on its own thread with default options; TearDown stops the server,
// joins run() and closes the store.
class TxnServer : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = (dir_.path() / "store.gsdb").string();
        auto opened = DurableNetwork::open(path_);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        net_ = std::move(opened).value();
        ASSERT_TRUE(net_->addUser("Ann Lee", 1990, 12345).ok());
        ASSERT_TRUE(net_->addUser("Bo Rand", 1985, 54321).ok());
        session_ = std::make_unique<Session>(Session{path_, *net_, 0});
        auto started = Server::start(*session_, ServerOptions{});
        if (auto* error = std::get_if<std::string>(&started)) {
            FAIL() << "Server::start: " << *error;
        }
        server_ = std::move(std::get<std::unique_ptr<Server>>(started));
        ASSERT_NE(server_, nullptr);
        runThread_ = std::thread([this] { server_->run(); });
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

    std::uint16_t port() const { return server_->port(); }

    ScratchDir dir_;
    std::string path_;
    std::unique_ptr<DurableNetwork> net_;
    std::unique_ptr<Session> session_;
    std::unique_ptr<Server> server_;
    std::thread runThread_;
};

// M-002-S3-dpvz normal: while one connection holds an open transaction with
// queued changes, stats on a second connection shows none of them; after the
// commit it shows all of them.
TEST_F(TxnServer, QueuedChangesHiddenUntilCommit_M_002_S3_dpvz) {
    std::optional<Connection> writer = connectWhenFree(port());
    ASSERT_TRUE(writer.has_value());
    std::optional<Connection> reader = connectWhenFree(port());
    ASSERT_TRUE(reader.has_value());

    const Response begun = callLine(*writer, "begin");
    EXPECT_EQ(begun.code, 0) << begun.err;
    EXPECT_EQ(begun.out, "transaction begun\n");
    const Response user = callLine(*writer, "add-user Cy Dove 1991 11111");
    EXPECT_EQ(user.code, 0) << user.err;
    EXPECT_EQ(user.out, "queued add-user id=2\n");
    const Response link = callLine(*writer, "add-friend 0 2");
    EXPECT_EQ(link.code, 0) << link.err;
    EXPECT_EQ(link.out, "queued add-friend a=0 b=2\n");
    const Response other = callLine(*writer, "add-friend 0 1");
    EXPECT_EQ(other.code, 0) << other.err;
    EXPECT_EQ(other.out, "queued add-friend a=0 b=1\n");

    const Response during = callLine(*reader, "stats");
    EXPECT_EQ(during.code, 0) << during.err;
    EXPECT_TRUE(startsWith(during.out, "stats users=2 friend_records=0 ")) << during.out;

    const Response committed = callLine(*writer, "commit");
    EXPECT_EQ(committed.code, 0) << committed.err;
    EXPECT_EQ(committed.out, "committed changes=3\n");

    const Response after = callLine(*reader, "stats");
    EXPECT_EQ(after.code, 0) << after.err;
    EXPECT_TRUE(startsWith(after.out, "stats users=3 friend_records=4 ")) << after.out;
}

// M-002-S9-dpvz error: begin inside an open transaction, and commit or
// rollback with none open, are answered with code 2 and the refusal text.
TEST_F(TxnServer, RefusedTransactionLinesAreCodeTwo_M_002_S9_dpvz) {
    std::optional<Connection> connection = connectWhenFree(port());
    ASSERT_TRUE(connection.has_value());

    const Response commit = callLine(*connection, "commit");
    EXPECT_EQ(commit.code, 2) << commit.err;
    EXPECT_TRUE(contains(commit.err, "commit: no open transaction")) << commit.err;
    const Response rollback = callLine(*connection, "rollback");
    EXPECT_EQ(rollback.code, 2) << rollback.err;
    EXPECT_TRUE(contains(rollback.err, "rollback: no open transaction")) << rollback.err;

    const Response begun = callLine(*connection, "begin");
    EXPECT_EQ(begun.code, 0) << begun.err;
    EXPECT_EQ(begun.out, "transaction begun\n");
    const Response again = callLine(*connection, "begin");
    EXPECT_EQ(again.code, 2) << again.err;
    EXPECT_TRUE(contains(again.err, "begin: a transaction is already open")) << again.err;
    const Response rolled = callLine(*connection, "rollback");
    EXPECT_EQ(rolled.code, 0) << rolled.err;
    EXPECT_EQ(rolled.out, "rolled back changes=0\n");
}

// M-002-S9-dpvz error: a queued add-friend naming an unknown user gets the
// code and error text the direct add-friend gets and is not queued.
TEST_F(TxnServer, QueuedAddFriendUnknownUserMatchesDirect_M_002_S9_dpvz) {
    std::optional<Connection> connection = connectWhenFree(port());
    ASSERT_TRUE(connection.has_value());

    const Response direct = callLine(*connection, "add-friend 0 99");
    ASSERT_NE(direct.code, 0) << "direct add-friend of an unknown user succeeded";
    ASSERT_NE(direct.code, -1) << direct.err;
    ASSERT_FALSE(direct.err.empty());

    const Response begun = callLine(*connection, "begin");
    EXPECT_EQ(begun.code, 0) << begun.err;
    const Response queued = callLine(*connection, "add-friend 0 99");
    EXPECT_EQ(queued.code, direct.code);
    EXPECT_EQ(queued.out, direct.out);
    EXPECT_EQ(queued.err, direct.err);
    const Response committed = callLine(*connection, "commit");
    EXPECT_EQ(committed.code, 0) << committed.err;
    EXPECT_EQ(committed.out, "committed changes=0\n");

    const Response stats = callLine(*connection, "stats");
    EXPECT_TRUE(startsWith(stats.out, "stats users=2 friend_records=0 ")) << stats.out;
}

}  // namespace
