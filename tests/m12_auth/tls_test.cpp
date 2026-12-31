#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>

#include "m12_support.h"
#include "protocol.h"

// TlsTransport (built only with -DGRAPHSTORE_TLS=ON): graphstore_server with
// --tls-cert, --tls-key and --token-file, graphstore_client with --tls-ca,
// and a TLS follower, using certificates graphstore_make_test_certs writes
// into each test's temp dir.
namespace {

using graphstore::test::m12::Child;
using graphstore::test::m12::Clock;
using graphstore::test::m12::contains;
using graphstore::test::m12::field;
using graphstore::test::m12::fileText;
using graphstore::test::m12::fs::path;
using graphstore::test::m12::lines;
using graphstore::test::m12::randomToken;
using graphstore::test::m12::runToEnd;
using graphstore::test::m12::ScratchDir;
using graphstore::test::m12::spawnChild;
using graphstore::test::m12::stopChild;
using graphstore::test::m12::waitListening;
using graphstore::test::m12::writeTokenFile;

constexpr const char* kServer = GRAPHSTORE_M12_SERVER;
constexpr const char* kClient = GRAPHSTORE_M12_CLIENT;
constexpr const char* kCli = GRAPHSTORE_M12_CLI;
constexpr const char* kCerts = GRAPHSTORE_M12_CERTS;

std::string redact(std::string text, const std::string& token) {
    for (std::size_t at = text.find(token); at != std::string::npos; at = text.find(token, at)) {
        text.replace(at, token.size(), "<token>");
    }
    return text;
}

// One TLS test: certificates, a token file and stores under a temp dir, and
// the server children it started, stopped by PID at the end.
class TlsTransport : public ::testing::Test {
protected:
    void SetUp() override {
        const int rc = runToEnd({kCerts, dir_.path().string()}, at("certs.out"), at("certs.err"));
        ASSERT_EQ(rc, 0) << "graphstore_make_test_certs: " << fileText(at("certs.err"));
        token_ = randomToken(32);
        ASSERT_TRUE(writeTokenFile(at("server.token"), token_, 0600));
    }

    void TearDown() override {
        for (Child& child : children_) {
            stopChild(child);
        }
    }

    path at(const std::string& name) const { return dir_.path() / name; }

    // post: a store at <dir>/<name> loaded from tests/data/small_users.txt
    std::string makeStore(const std::string& name) {
        const std::string store = at(name).string();
        const int rc = runToEnd(
            {kCli, "load", store, std::string(GRAPHSTORE_TEST_DATA_DIR) + "/small_users.txt"},
            at(name + ".load.out"), at(name + ".load.err"));
        EXPECT_EQ(rc, 0) << fileText(at(name + ".load.err"));
        return store;
    }

    // post: graphstore_server on store with extra flags, listening; its port
    std::optional<std::uint16_t> startServer(const std::string& name, const std::string& store,
                                             const std::vector<std::string>& flags) {
        std::vector<std::string> argv = {kServer, store, "--port", "0"};
        argv.insert(argv.end(), flags.begin(), flags.end());
        children_.push_back(spawnChild(argv, at(name + ".out"), at(name + ".err")));
        Child& child = children_.back();
        if (child.pid < 0) {
            ADD_FAILURE() << "spawn graphstore_server failed";
            return std::nullopt;
        }
        int exitCode = -1;
        std::optional<std::uint16_t> port = waitListening(child, exitCode);
        if (!port) {
            ADD_FAILURE() << name << ": graphstore_server printed no listening line (exit "
                          << exitCode << "); stderr: " << redact(fileText(at(name + ".err")), token_);
        }
        return port;
    }

    // post: a TLS leader-or-standalone server with the token; its port
    std::optional<std::uint16_t> startTlsServer(const std::string& name, const std::string& store,
                                                bool leader) {
        std::vector<std::string> flags = {"--token-file", at("server.token").string(), "--tls-cert",
                                          at("server.pem").string(), "--tls-key",
                                          at("server.key").string()};
        if (leader) {
            flags.push_back("--leader");
        }
        return startServer(name, store, flags);
    }

    // post: graphstore_client run to its end; exit code, out and err texts
    int client(const std::string& name, const std::vector<std::string>& args, std::string& out,
               std::string& err) {
        std::vector<std::string> argv = {kClient};
        argv.insert(argv.end(), args.begin(), args.end());
        const int rc = runToEnd(argv, at(name + ".out"), at(name + ".err"));
        out = fileText(at(name + ".out"));
        err = fileText(at(name + ".err"));
        return rc;
    }

    // post: the TLS client flags with the CA ca and the token
    std::vector<std::string> tlsArgs(std::uint16_t port, const std::string& ca,
                                     const std::vector<std::string>& words) {
        std::vector<std::string> args = {"--port", std::to_string(port), "--tls-ca",
                                         at(ca).string(), "--token-file",
                                         at("server.token").string()};
        args.insert(args.end(), words.begin(), words.end());
        return args;
    }

    ScratchDir dir_;
    std::string token_;
    std::vector<Child> children_;
};

// post: a blocking loopback socket to port with 10 s send and receive
//       timeouts; -1 on failure
int tcpConnect(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    timeval limit{10, 0};
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit) != 0 ||
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit) != 0 ||
        ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

// The result of one OpenSSL client handshake against the server.
struct Handshake {
    bool done = false;
    int version = 0;
    long verify = -1;
    std::string greeting;
};

// post: a TLS handshake to port verifying against caFile and 127.0.0.1,
//       with the protocol version capped at maxVersion (0 for none); when
//       it completes, kMagic is sent and the greeting frame's stdout read
Handshake opensslHandshake(std::uint16_t port, const std::string& caFile, int maxVersion) {
    Handshake result;
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (ctx == nullptr) {
        return result;
    }
    const int fd = tcpConnect(port);
    SSL* ssl = nullptr;
    if (fd >= 0 && SSL_CTX_load_verify_locations(ctx, caFile.c_str(), nullptr) == 1 &&
        (maxVersion == 0 || SSL_CTX_set_max_proto_version(ctx, maxVersion) == 1)) {
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        ssl = SSL_new(ctx);
    }
    if (ssl != nullptr && X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), "127.0.0.1") == 1 &&
        SSL_set_fd(ssl, fd) == 1 && SSL_connect(ssl) == 1) {
        result.done = true;
        result.version = SSL_version(ssl);
        result.verify = SSL_get_verify_result(ssl);
        const std::string magic(graphstore::server::kMagic.begin(),
                                graphstore::server::kMagic.end());
        std::size_t written = 0;
        unsigned char header[4] = {0, 0, 0, 0};
        std::size_t got = 0;
        if (SSL_write_ex(ssl, magic.data(), magic.size(), &written) == 1 &&
            written == magic.size()) {
            std::size_t have = 0;
            while (have < sizeof header &&
                   SSL_read_ex(ssl, header + have, sizeof header - have, &got) == 1) {
                have += got;
            }
            if (have == sizeof header) {
                const std::size_t length = (std::size_t{header[0]} << 24) |
                                           (std::size_t{header[1]} << 16) |
                                           (std::size_t{header[2]} << 8) | std::size_t{header[3]};
                std::string payload(length, '\0');
                std::size_t filled = 0;
                while (filled < length &&
                       SSL_read_ex(ssl, payload.data() + filled, length - filled, &got) == 1) {
                    filled += got;
                }
                if (filled == length) {
                    if (auto decoded = graphstore::server::decodeResponse(payload)) {
                        result.greeting = decoded->out;
                    }
                }
            }
        }
    }
    if (ssl != nullptr) {
        SSL_free(ssl);
    }
    if (fd >= 0) {
        ::close(fd);
    }
    SSL_CTX_free(ctx);
    return result;
}

// M-004-S2-dpvz normal: a TLS server with a token; an OpenSSL client
// verifying ca.pem and 127.0.0.1 completes a TLS 1.3 handshake and reads
// the GSP1 greeting inside it, a client capped at TLS 1.2 is refused, and
// graphstore_client --tls-ca round trips stats and an authenticated
// add-user that a later stats shows.
TEST_F(TlsTransport, RoundTripStatsAndAddUser_M_004_S2_dpvz) {
    const std::string store = makeStore("store.gsdb");
    const std::optional<std::uint16_t> port = startTlsServer("server", store, false);
    ASSERT_TRUE(port.has_value());

    const Handshake tls13 = opensslHandshake(*port, at("ca.pem").string(), 0);
    ASSERT_TRUE(tls13.done) << "the TLS handshake with ca.pem did not complete";
    EXPECT_EQ(tls13.version, TLS1_3_VERSION);
    EXPECT_EQ(tls13.verify, X509_V_OK);
    EXPECT_EQ(tls13.greeting, "graphstore_server protocol=1 auth=token\n");
    const Handshake tls12 = opensslHandshake(*port, at("ca.pem").string(), TLS1_2_VERSION);
    EXPECT_FALSE(tls12.done) << "a client capped at TLS 1.2 completed a handshake";

    std::string out;
    std::string err;
    EXPECT_EQ(client("stats1", tlsArgs(*port, "ca.pem", {"stats"}), out, err), 0)
        << redact(err, token_);
    EXPECT_EQ(out.rfind("stats users=9 ", 0), 0u) << out;
    EXPECT_EQ(client("add", tlsArgs(*port, "ca.pem", {"add-user", "Zed", "Quill", "1990", "90210"}),
                     out, err),
              0)
        << redact(err, token_);
    EXPECT_EQ(client("stats2", tlsArgs(*port, "ca.pem", {"stats"}), out, err), 0)
        << redact(err, token_);
    EXPECT_EQ(out.rfind("stats users=10 ", 0), 0u) << out;
}

// post: the code 0 role line of the server on port, or ""
std::string roleLine(const std::string& out, int rc) {
    if (rc != 0) {
        return "";
    }
    for (const std::string& line : lines(out)) {
        if (line.rfind("role=", 0) == 0) {
            return line;
        }
    }
    return "";
}

// M-004-S4-dpvz edge: a TLS leader with the token and a follower started
// with --follow-tls-ca and --follow-token-file; the follower catches up
// with the leader's writes and its role line shows connected=yes.
TEST_F(TlsTransport, FollowerOverTlsCatchesUp_M_004_S4_dpvz) {
    const std::string leaderStore = makeStore("leader.gsdb");
    const std::string followerStore = makeStore("follower.gsdb");
    const std::optional<std::uint16_t> leader = startTlsServer("leader", leaderStore, true);
    ASSERT_TRUE(leader.has_value());

    std::string out;
    std::string err;
    for (const char* first : {"Zed", "Yara", "Xeno"}) {
        ASSERT_EQ(client(std::string("add") + first,
                         tlsArgs(*leader, "ca.pem", {"add-user", first, "Quill", "1990", "90210"}),
                         out, err),
                  0)
            << redact(err, token_);
    }
    const std::string leaderRole =
        roleLine(out, client("leaderRole", tlsArgs(*leader, "ca.pem", {"role"}), out, err));
    const std::optional<std::string> nextLsn = field(leaderRole, "next_lsn");
    ASSERT_TRUE(nextLsn.has_value()) << "leader role line: '" << leaderRole << "'";
    const std::uint64_t wantApplied = std::stoull(*nextLsn) - 1;

    const std::optional<std::uint16_t> follower = startServer(
        "follower", followerStore,
        {"--follow-host", "127.0.0.1", "--follow-port", std::to_string(*leader), "--follow-tls-ca",
         at("ca.pem").string(), "--follow-token-file", at("server.token").string()});
    ASSERT_TRUE(follower.has_value());

    const auto deadline = Clock::now() + std::chrono::seconds(30);
    std::string role;
    bool caughtUp = false;
    while (!caughtUp && Clock::now() < deadline) {
        role = roleLine(out, client("followerRole", {"--port", std::to_string(*follower), "role"},
                                    out, err));
        const std::optional<std::string> applied = field(role, "applied_lsn");
        caughtUp = field(role, "connected") == std::optional<std::string>("yes") && applied &&
                   *applied == std::to_string(wantApplied);
        if (!caughtUp) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    ASSERT_TRUE(caughtUp) << "follower role line after 30 s: '" << role << "', want connected=yes"
                          << " applied_lsn=" << wantApplied << "; follower stderr: "
                          << redact(fileText(at("follower.err")), token_);
    EXPECT_EQ(client("followerStats", {"--port", std::to_string(*follower), "stats"}, out, err), 0)
        << err;
    EXPECT_EQ(out.rfind("stats users=12 ", 0), 0u) << out;
}

// M-004-S7-dpvz error: against a TLS server that a ca.pem client reaches,
// a client with other-ca.pem and a plaintext client each exit 6 with
// stderr naming the server as 127.0.0.1:<port>.
TEST_F(TlsTransport, BadCaAndPlaintextClientExitSix_M_004_S7_dpvz) {
    const std::string store = makeStore("store.gsdb");
    const std::optional<std::uint16_t> port = startTlsServer("server", store, false);
    ASSERT_TRUE(port.has_value());
    const std::string where = "127.0.0.1:" + std::to_string(*port);

    std::string out;
    std::string err;
    ASSERT_EQ(client("good", tlsArgs(*port, "ca.pem", {"stats"}), out, err), 0)
        << "the ca.pem client failed: " << redact(err, token_);

    EXPECT_EQ(client("badCa", tlsArgs(*port, "other-ca.pem", {"stats"}), out, err), 6)
        << redact(out + err, token_);
    EXPECT_TRUE(contains(err, where)) << "bad CA stderr does not name " << where << ": "
                                      << redact(err, token_);

    EXPECT_EQ(client("plain", {"--port", std::to_string(*port), "stats"}, out, err), 6) << out + err;
    EXPECT_TRUE(contains(err, where)) << "plaintext client stderr does not name " << where << ": "
                                      << err;
}

}  // namespace
