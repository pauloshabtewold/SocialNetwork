// graphstore_client: sends graphstore commands to a running graphstore_server.
//
//   graphstore_client [--host H] --port P [--token-file F] [--allow-plaintext-auth]
//                     [--tls-ca F] <command> [args]
//   graphstore_client [--host H] --port P [same flags]
//
// With a command it prints the server's stdout and stderr for that command
// unchanged and exits with its code, so a script can swap graphstore for
// graphstore_client. The words are joined with spaces and the server splits
// the line again on spaces, tabs and CRs, so an argument holding one arrives
// as several words. A name in add-user still gets the CLI's answer; an
// argument with a tab or CR, which the CLI refuses, or a number argument
// holding a space does not. Without a command it reads commands from stdin like
// graphstore shell: blank lines and lines starting with # are skipped, quit or
// exit ends it, and each stderr line of a failed command is prefixed with
// 'error <command>: '. The flags come before the command words. --token-file
// sends the token in that file after the greeting and is refused without
// --tls-ca unless --allow-plaintext-auth is given; --tls-ca, in a build
// configured with -DGRAPHSTORE_TLS=ON only, makes the connection TLS with the
// server's certificate checked against that CA and the dialed address. The
// token is read from the file only, so it never appears in argv or output.
//
// Exit codes: the command's code (0 to 4) for one command; 0, or 1 when a
// command failed, for stdin; 2 usage, a refused token file, a token over
// plaintext without --allow-plaintext-auth or --tls-ca in a build without
// TLS; 5 the server is at its connection cap, over TLS too, where the
// server's plaintext busy frame comes before any handshake; 6 a connection,
// TLS or protocol failure, a server that does not answer the connect, the
// greeting or the auth line within 10 s included.

#include <cstdint>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <signal.h>

#include "auth.h"
#include "bench_data.h"
#include "client.h"
#include "commands.h"
#include "protocol.h"
#include "tls_stream.h"

namespace {

using graphstore::cli::kExitOk;
using graphstore::cli::kExitShellFailed;
using graphstore::cli::kExitUsage;
using graphstore::server::ClientError;
using graphstore::server::Connection;
using graphstore::server::kExitProtocol;
using graphstore::server::kMaxPort;
using graphstore::server::Response;

// The same bound as the TLS handshake (kClientHandshakeTimeoutMs).
constexpr int kOpenTimeoutMs = graphstore::server::kClientHandshakeTimeoutMs;

struct Args {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    std::string tokenFile;
    bool allowPlaintextAuth = false;
    graphstore::server::ClientOptions options;
    std::vector<std::string> words;
};

// post: the usage line on stderr and kExitUsage
int usage() {
    std::cerr << "usage: graphstore_client [--host H] --port P [--token-file F]"
                 " [--allow-plaintext-auth] [--tls-ca F] [command words...]\n";
    return kExitUsage;
}

// post: the flags, each at most once and --port required, and the command
//       words after them; nothing for any other argv
std::optional<Args> parseArgs(int argc, char** argv) {
    Args args;
    std::set<std::string> seen;
    int i = 1;
    while (i < argc && std::string(argv[i]).rfind("--", 0) == 0) {
        const std::string flag = argv[i];
        if (!seen.insert(flag).second) {
            return std::nullopt;
        }
        if (flag == "--allow-plaintext-auth") {
            args.allowPlaintextAuth = true;
            i += 1;
            continue;
        }
        if (i + 1 >= argc) {
            return std::nullopt;
        }
        const std::string value = argv[i + 1];
        const std::optional<std::uint64_t> number = graphstore::benchdata::parseWhole(value);
        if (flag == "--host" && graphstore::server::isIpv4Literal(value)) {
            args.host = value;
        } else if (flag == "--port" && number && *number <= kMaxPort) {
            args.port = static_cast<std::uint16_t>(*number);
        } else if (flag == "--token-file" && !value.empty()) {
            args.tokenFile = value;
        } else if (flag == "--tls-ca" && !value.empty()) {
            args.options.tls.caFile = value;
        } else {
            return std::nullopt;
        }
        i += 2;
    }
    if (!seen.contains("--port")) {
        return std::nullopt;
    }
    args.words.assign(argv + i, argv + argc);
    return args;
}

// post: each line of text on err behind prefix
void copyLines(std::ostream& err, const std::string& prefix, const std::string& text) {
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        err << prefix << line << "\n";
    }
}

// post: words sent as one request line, the response's stdout and stderr
//       printed and its code returned; the error's code after its message
//       when there is no response
int runOne(Connection& connection, const std::vector<std::string>& words) {
    std::string line;
    for (const std::string& word : words) {
        line += (line.empty() ? "" : " ") + word;
    }
    std::variant<Response, ClientError> result = connection.call(line);
    if (const ClientError* error = std::get_if<ClientError>(&result)) {
        std::cerr << error->message << "\n";
        return error->code;
    }
    const Response& response = std::get<Response>(result);
    std::cout << response.out << std::flush;
    std::cerr << response.err << std::flush;
    return response.code;
}

// Mirrors graphstore shell (tools/cli/commands.cpp runShell), so a session
// fed to either prints the same lines.
int runSession(Connection& connection) {
    bool failed = false;
    std::string line;
    while (std::getline(std::cin, line)) {
        const std::vector<std::string> words = graphstore::cli::splitWords(line);
        if (words.empty() || words[0][0] == '#') {
            continue;
        }
        if (words[0] == "quit" || words[0] == "exit") {
            break;
        }
        std::variant<Response, ClientError> result = connection.call(line);
        if (const ClientError* error = std::get_if<ClientError>(&result)) {
            std::cerr << error->message << "\n";
            return kExitProtocol;
        }
        const Response& response = std::get<Response>(result);
        std::cout << response.out << std::flush;
        copyLines(std::cerr, "error " + words[0] + ": ", response.err);
        std::cerr.flush();
        if (response.code != kExitOk) {
            failed = true;
        }
    }
    return failed ? kExitShellFailed : kExitOk;
}

}  // namespace

int main(int argc, char** argv) {
    std::optional<Args> args = parseArgs(argc, argv);
    if (!args) {
        return usage();
    }
    if (args->options.tls.clientEnabled() && !graphstore::server::tlsBuilt()) {
        std::cerr << "graphstore_client: " << graphstore::server::kTlsNotBuilt << "\n";
        return kExitUsage;
    }
    // Refused before any socket exists, so no token crosses a plaintext
    // connection by accident.
    if (!args->tokenFile.empty() && !args->options.tls.clientEnabled() &&
        !args->allowPlaintextAuth) {
        std::cerr << "graphstore_client: refused: --token-file sends the token in plaintext; use"
                     " TLS (--tls-ca, built with -DGRAPHSTORE_TLS=ON) or pass"
                     " --allow-plaintext-auth\n";
        return kExitUsage;
    }
    if (!args->tokenFile.empty()) {
        auto loaded = graphstore::server::loadTokenFile(args->tokenFile);
        if (loaded.index() == 1) {
            std::cerr << "graphstore_client: " << std::get<1>(loaded) << "\n";
            return kExitUsage;
        }
        args->options.token = std::move(std::get<0>(loaded));
    }
    // A server that closes mid-request must not kill the client; the socket
    // also suppresses SIGPIPE itself where the OS allows.
    signal(SIGPIPE, SIG_IGN);
    // The connect, the greeting and the auth answer are bounded like the TLS
    // handshake, so a wrong port whose peer never answers exits 6 instead of
    // hanging; the command answers themselves wait without limit.
    args->options.timeoutMs = kOpenTimeoutMs;
    std::variant<Connection, ClientError> opened =
        Connection::open(args->host, args->port, args->options);
    if (const ClientError* error = std::get_if<ClientError>(&opened)) {
        std::cerr << error->message << "\n";
        return error->code;
    }
    Connection& connection = std::get<Connection>(opened);
    return args->words.empty() ? runSession(connection) : runOne(connection, args->words);
}
