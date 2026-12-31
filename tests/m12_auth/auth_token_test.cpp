#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include "auth.h"
#include "m12_support.h"
#include "protocol.h"

// AuthToken: token files, the constant-time compare and the auth exchange of
// graphstore_server and graphstore_client over plain TCP (with
// --allow-plaintext-auth), driven through the real programs.
namespace {

using graphstore::server::IoResult;
using graphstore::server::loadTokenFile;
using graphstore::server::Response;
using graphstore::server::tokensEqual;
using graphstore::test::m12::Child;
using graphstore::test::m12::contains;
using graphstore::test::m12::fileText;
using graphstore::test::m12::fs::path;
using graphstore::test::m12::hasLineStarting;
using graphstore::test::m12::randomToken;
using graphstore::test::m12::rawCall;
using graphstore::test::m12::rawConnect;
using graphstore::test::m12::rawFrame;
using graphstore::test::m12::runToEnd;
using graphstore::test::m12::ScratchDir;
using graphstore::test::m12::spawnChild;
using graphstore::test::m12::stopChild;
using graphstore::test::m12::waitListening;
using graphstore::test::m12::writeTokenFile;

constexpr const char* kServer = GRAPHSTORE_M12_SERVER;
constexpr const char* kClient = GRAPHSTORE_M12_CLIENT;
constexpr const char* kCli = GRAPHSTORE_M12_CLI;

// post: text with every token replaced by '<token>', for failure messages
std::string redact(std::string text, const std::vector<std::string>& tokens) {
    for (const std::string& token : tokens) {
        if (token.empty()) {
            continue;
        }
        for (std::size_t at = text.find(token); at != std::string::npos;
             at = text.find(token, at)) {
            text.replace(at, token.size(), "<token>");
        }
    }
    return text;
}

// post: a store at dir/store.gsdb loaded from tests/data/small_users.txt
std::string makeStore(const ScratchDir& dir) {
    const std::string store = (dir.path() / "store.gsdb").string();
    const int rc = runToEnd({kCli, "load", store,
                             std::string(GRAPHSTORE_TEST_DATA_DIR) + "/small_users.txt"},
                            dir.path() / "load.out", dir.path() / "load.err");
    EXPECT_EQ(rc, 0) << fileText(dir.path() / "load.err");
    return store;
}

// A graphstore_server over plain TCP that takes the token in tokenFile.
struct TokenServer {
    Child child;
    std::optional<std::uint16_t> port;
    ~TokenServer() { stopChild(child); }
};

void startTokenServer(TokenServer& server, const ScratchDir& dir, const std::string& store,
                      const path& tokenFile, const std::vector<std::string>& tokens) {
    server.child = spawnChild({kServer, store, "--port", "0", "--token-file", tokenFile.string(),
                               "--allow-plaintext-auth"},
                              dir.path() / "server.out", dir.path() / "server.err");
    ASSERT_GE(server.child.pid, 0) << "spawn graphstore_server failed";
    int exitCode = -1;
    server.port = waitListening(server.child, exitCode);
    ASSERT_TRUE(server.port.has_value())
        << "graphstore_server --token-file --allow-plaintext-auth printed no listening line"
        << " (exit " << exitCode << "); stderr: "
        << redact(fileText(dir.path() / "server.err"), tokens);
}

// post: the first frame on a fresh raw connection, which is the greeting
std::optional<Response> greeting(int fd) {
    IoResult io = IoResult::Ok;
    return rawFrame(fd, io, 10000);
}

// M-004-S3-dpvz edge: tokensEqual is true only for the exact token, false
// for its one-byte-short prefix, a one-byte extension and a one-byte change.
TEST(AuthToken, TokensEqualOnlyForExactToken_M_004_S3_dpvz) {
    const std::string token = randomToken(32);
    std::string changed = token;
    changed[17] = changed[17] == 'a' ? 'b' : 'a';

    EXPECT_TRUE(tokensEqual(token, token));
    EXPECT_FALSE(tokensEqual(token.substr(0, token.size() - 1), token));
    EXPECT_FALSE(tokensEqual(token + "0", token));
    EXPECT_FALSE(tokensEqual(changed, token));
    EXPECT_FALSE(tokensEqual("", token));
}

// M-004-S3-dpvz edge: loadTokenFile loads a mode 0600 file whose first line
// is exactly 16 or exactly 1024 bytes; refuses first lines of 15 and 1025
// bytes and modes 0644 and 0610 with an error naming the file and never its
// content.
TEST(AuthToken, LoadTokenFileBounds_M_004_S3_dpvz) {
    ScratchDir dir;
    for (const std::size_t size : {std::size_t{16}, std::size_t{1024}}) {
        const std::string token = randomToken(size);
        const path file = dir.path() / ("ok" + std::to_string(size) + ".token");
        ASSERT_TRUE(writeTokenFile(file, token, 0600));
        const auto loaded = loadTokenFile(file.string());
        ASSERT_EQ(loaded.index(), 0u)
            << size << "-byte token file refused: " << redact(std::get<1>(loaded), {token});
        EXPECT_TRUE(std::get<0>(loaded) == token) << size << "-byte token loaded with other bytes";
    }

    struct Refused {
        std::string name;
        std::size_t size;
        mode_t mode;
    };
    for (const Refused& bad : {Refused{"short15", 15, 0600}, Refused{"long1025", 1025, 0600},
                               Refused{"mode0644", 32, 0644}, Refused{"mode0610", 32, 0610}}) {
        const std::string token = randomToken(bad.size);
        const path file = dir.path() / (bad.name + ".token");
        ASSERT_TRUE(writeTokenFile(file, token, bad.mode));
        const auto loaded = loadTokenFile(file.string());
        ASSERT_EQ(loaded.index(), 1u) << bad.name << " token file was loaded";
        EXPECT_TRUE(contains(std::get<1>(loaded), file.string()))
            << bad.name << " error does not name the file: " << redact(std::get<1>(loaded), {token});
        EXPECT_FALSE(contains(std::get<1>(loaded), token)) << bad.name << " error holds the token";
    }
}

// M-004-S3-dpvz edge: token files of 15 and 1025 bytes and modes 0644 and
// 0610 each make graphstore_server exit 2 naming the file, before it binds.
TEST(AuthToken, ServerExitsTwoOnBadTokenFile_M_004_S3_dpvz) {
    ScratchDir dir;
    const std::string store = makeStore(dir);
    struct Refused {
        std::string name;
        std::size_t size;
        mode_t mode;
    };
    for (const Refused& bad : {Refused{"short15", 15, 0600}, Refused{"long1025", 1025, 0600},
                               Refused{"mode0644", 32, 0644}, Refused{"mode0610", 32, 0610}}) {
        const std::string token = randomToken(bad.size);
        const path file = dir.path() / (bad.name + ".token");
        ASSERT_TRUE(writeTokenFile(file, token, bad.mode));
        const path out = dir.path() / (bad.name + ".out");
        const path err = dir.path() / (bad.name + ".err");
        const int rc = runToEnd({kServer, store, "--port", "0", "--token-file", file.string(),
                                 "--allow-plaintext-auth"},
                                out, err);
        const std::string errText = fileText(err);
        EXPECT_EQ(rc, 2) << bad.name << ": " << redact(errText, {token});
        EXPECT_TRUE(contains(errText, file.string()))
            << bad.name << " stderr does not name the file: " << redact(errText, {token});
        EXPECT_FALSE(hasLineStarting(fileText(out), "listening "))
            << bad.name << ": the server bound and listened";
        EXPECT_FALSE(contains(errText + fileText(out), token)) << bad.name << " output holds the token";
    }
}

// M-004-S3-dpvz edge: a server started with a mode 0600 token file whose
// first line is exactly 16 or exactly 1024 bytes accepts a client sending
// that token.
TEST(AuthToken, ServerAcceptsBoundaryTokens_M_004_S3_dpvz) {
    for (const std::size_t size : {std::size_t{16}, std::size_t{1024}}) {
        SCOPED_TRACE("token bytes " + std::to_string(size));
        ScratchDir dir;
        const std::string store = makeStore(dir);
        const std::string token = randomToken(size);
        const path file = dir.path() / "server.token";
        ASSERT_TRUE(writeTokenFile(file, token, 0600));
        TokenServer server;
        startTokenServer(server, dir, store, file, {token});
        if (HasFatalFailure()) {
            return;
        }

        const int fd = rawConnect(*server.port);
        ASSERT_GE(fd, 0);
        const std::optional<Response> hello = greeting(fd);
        ASSERT_TRUE(hello.has_value()) << "no greeting frame";
        EXPECT_EQ(hello->code, 0);
        const Response auth = rawCall(fd, "auth " + token);
        EXPECT_EQ(auth.code, 0) << redact(auth.err, {token});
        EXPECT_TRUE(contains(auth.out, "auth ok")) << redact(auth.out, {token});
        const Response stats = rawCall(fd, "stats");
        EXPECT_EQ(stats.code, 0) << stats.err;
        EXPECT_EQ(stats.out.rfind("stats users=9 ", 0), 0u) << stats.out;
        ::close(fd);

        const int rc = runToEnd({kClient, "--port", std::to_string(*server.port), "--token-file",
                                 file.string(), "--allow-plaintext-auth", "stats"},
                                dir.path() / "client.out", dir.path() / "client.err");
        EXPECT_EQ(rc, 0) << redact(fileText(dir.path() / "client.err"), {token});
        EXPECT_EQ(fileText(dir.path() / "client.out").rfind("stats users=9 ", 0), 0u);
    }
}

// M-004-S1-dpvz normal: a server with a token greets with
// 'graphstore_server protocol=1 auth=token', answers 'auth <token>' with
// code 0 'auth ok' and then stats with code 0; graphstore_client with the
// same token runs stats with code 0.
TEST(AuthToken, RightTokenGreetingAuthOkStats_M_004_S1_dpvz) {
    ScratchDir dir;
    const std::string store = makeStore(dir);
    const std::string token = randomToken(32);
    const path file = dir.path() / "server.token";
    ASSERT_TRUE(writeTokenFile(file, token, 0600));
    TokenServer server;
    startTokenServer(server, dir, store, file, {token});
    if (HasFatalFailure()) {
        return;
    }

    const int fd = rawConnect(*server.port);
    ASSERT_GE(fd, 0);
    const std::optional<Response> hello = greeting(fd);
    ASSERT_TRUE(hello.has_value()) << "no greeting frame";
    EXPECT_EQ(hello->code, 0);
    EXPECT_EQ(hello->out, "graphstore_server protocol=1 auth=token\n");
    const Response auth = rawCall(fd, "auth " + token);
    EXPECT_EQ(auth.code, 0) << redact(auth.err, {token});
    EXPECT_TRUE(contains(auth.out, "auth ok")) << redact(auth.out, {token});
    const Response stats = rawCall(fd, "stats");
    EXPECT_EQ(stats.code, 0) << stats.err;
    EXPECT_EQ(stats.out.rfind("stats users=9 ", 0), 0u) << stats.out;
    ::close(fd);

    const int rc = runToEnd({kClient, "--port", std::to_string(*server.port), "--token-file",
                             file.string(), "--allow-plaintext-auth", "stats"},
                            dir.path() / "client.out", dir.path() / "client.err");
    EXPECT_EQ(rc, 0) << redact(fileText(dir.path() / "client.err"), {token});
    EXPECT_EQ(fileText(dir.path() / "client.out").rfind("stats users=9 ", 0), 0u);
}

// post: after a code 6 'auth: refused' frame the server sends no further
//       frame and closes the connection
void expectRefusedAndClosed(int fd, const Response& answer, const std::vector<std::string>& tokens) {
    EXPECT_EQ(answer.code, 6) << redact(answer.out + answer.err, tokens);
    EXPECT_TRUE(contains(answer.err, "auth: refused")) << redact(answer.err, tokens);
    IoResult io = IoResult::Ok;
    const std::optional<Response> next = rawFrame(fd, io, 5000);
    EXPECT_FALSE(next.has_value()) << "a second frame after the refusal: code " << next->code;
    EXPECT_EQ(io, IoResult::Closed) << "the connection was not closed after the refusal";
}

// M-004-S5-dpvz error: a wrong token on the auth line gets one code 6
// 'auth: refused' frame and the connection closes.
TEST(AuthToken, WrongTokenRefusedAndClosed_M_004_S5_dpvz) {
    ScratchDir dir;
    const std::string store = makeStore(dir);
    const std::string token = randomToken(32);
    const std::string wrong = randomToken(32);
    const path file = dir.path() / "server.token";
    ASSERT_TRUE(writeTokenFile(file, token, 0600));
    TokenServer server;
    startTokenServer(server, dir, store, file, {token, wrong});
    if (HasFatalFailure()) {
        return;
    }

    const int fd = rawConnect(*server.port);
    ASSERT_GE(fd, 0);
    const std::optional<Response> hello = greeting(fd);
    ASSERT_TRUE(hello.has_value()) << "no greeting frame";
    EXPECT_EQ(hello->out, "graphstore_server protocol=1 auth=token\n");
    expectRefusedAndClosed(fd, rawCall(fd, "auth " + wrong), {token, wrong});
    ::close(fd);
}

// M-004-S5-dpvz error: a first request that is not an auth line (stats)
// gets one code 6 'auth: refused' frame and the connection closes.
TEST(AuthToken, NonAuthFirstRequestRefusedAndClosed_M_004_S5_dpvz) {
    ScratchDir dir;
    const std::string store = makeStore(dir);
    const std::string token = randomToken(32);
    const path file = dir.path() / "server.token";
    ASSERT_TRUE(writeTokenFile(file, token, 0600));
    TokenServer server;
    startTokenServer(server, dir, store, file, {token});
    if (HasFatalFailure()) {
        return;
    }

    const int fd = rawConnect(*server.port);
    ASSERT_GE(fd, 0);
    const std::optional<Response> hello = greeting(fd);
    ASSERT_TRUE(hello.has_value()) << "no greeting frame";
    EXPECT_EQ(hello->out, "graphstore_server protocol=1 auth=token\n");
    expectRefusedAndClosed(fd, rawCall(fd, "stats"), {token});
    ::close(fd);
}

// M-004-S5-dpvz error: with a token configured, the server's stdout and
// stderr and every graphstore_client output never hold the server's token
// or a wrong token a client sent, across right-token, wrong-token and
// no-token clients and raw auth lines.
TEST(AuthToken, TokenNeverInProgramOutput_M_004_S5_dpvz) {
    ScratchDir dir;
    const std::string store = makeStore(dir);
    const std::string token = randomToken(32);
    const std::string wrong = randomToken(32);
    const path file = dir.path() / "server.token";
    const path wrongFile = dir.path() / "wrong.token";
    ASSERT_TRUE(writeTokenFile(file, token, 0600));
    ASSERT_TRUE(writeTokenFile(wrongFile, wrong, 0600));
    TokenServer server;
    startTokenServer(server, dir, store, file, {token, wrong});
    if (HasFatalFailure()) {
        return;
    }
    const std::string port = std::to_string(*server.port);
    std::vector<path> captured = {dir.path() / "server.out", dir.path() / "server.err"};

    const int right = runToEnd({kClient, "--port", port, "--token-file", file.string(),
                                "--allow-plaintext-auth", "stats"},
                               dir.path() / "right.out", dir.path() / "right.err");
    EXPECT_EQ(right, 0) << "right-token client failed: "
                        << redact(fileText(dir.path() / "right.err"), {token, wrong});
    const int bad = runToEnd({kClient, "--port", port, "--token-file", wrongFile.string(),
                              "--allow-plaintext-auth", "stats"},
                             dir.path() / "wrong.out", dir.path() / "wrong.err");
    EXPECT_NE(bad, 0) << "wrong-token client succeeded";
    const int none = runToEnd({kClient, "--port", port, "stats"}, dir.path() / "none.out",
                              dir.path() / "none.err");
    EXPECT_NE(none, 0) << "no-token client succeeded";
    for (const char* name : {"right", "wrong", "none"}) {
        captured.push_back(dir.path() / (std::string(name) + ".out"));
        captured.push_back(dir.path() / (std::string(name) + ".err"));
    }

    for (const std::string& sent : {token, wrong}) {
        const int fd = rawConnect(*server.port);
        ASSERT_GE(fd, 0);
        ASSERT_TRUE(greeting(fd).has_value());
        const Response answer = rawCall(fd, "auth " + sent);
        EXPECT_FALSE(contains(answer.out + answer.err, token)) << "a response holds the token";
        EXPECT_FALSE(contains(answer.out + answer.err, wrong)) << "a response holds the wrong token";
        ::close(fd);
    }
    stopChild(server.child);

    for (const path& output : captured) {
        const std::string text = fileText(output);
        EXPECT_FALSE(contains(text, token)) << output.filename() << " holds the server token";
        EXPECT_FALSE(contains(text, wrong)) << output.filename() << " holds the wrong token";
    }
}

}  // namespace
