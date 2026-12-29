// graphstore_client: sends graphstore commands to a running graphstore_server.
//
//   graphstore_client [--host H] --port P <command> [args]
//   graphstore_client [--host H] --port P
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
// 'error <command>: '. The flags come before the command words.
//
// Exit codes: the command's code (0 to 4) for one command; 0, or 1 when a
// command failed, for stdin; 2 usage; 5 the server is at its connection cap;
// 6 a connection or protocol failure.

#include <cstdint>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include <signal.h>

#include "bench_data.h"
#include "client.h"
#include "commands.h"
#include "protocol.h"

namespace {

using graphstore::cli::kExitOk;
using graphstore::cli::kExitShellFailed;
using graphstore::cli::kExitUsage;
using graphstore::server::ClientError;
using graphstore::server::Connection;
using graphstore::server::kExitProtocol;
using graphstore::server::kMaxPort;
using graphstore::server::Response;

struct Args {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    std::vector<std::string> words;
};

// post: the usage line on stderr and kExitUsage
int usage() {
    std::cerr << "usage: graphstore_client [--host H] --port P [command words...]\n";
    return kExitUsage;
}

// post: the flags, each at most once and --port required, and the command
//       words after them; nothing for any other argv
std::optional<Args> parseArgs(int argc, char** argv) {
    Args args;
    bool seenHost = false;
    bool seenPort = false;
    int i = 1;
    for (; i < argc && std::string(argv[i]).rfind("--", 0) == 0; i += 2) {
        if (i + 1 >= argc) {
            return std::nullopt;
        }
        const std::string flag = argv[i];
        const std::string value = argv[i + 1];
        const std::optional<std::uint64_t> number = graphstore::benchdata::parseWhole(value);
        if (flag == "--host" && !seenHost && graphstore::server::isIpv4Literal(value)) {
            args.host = value;
            seenHost = true;
        } else if (flag == "--port" && !seenPort && number && *number <= kMaxPort) {
            args.port = static_cast<std::uint16_t>(*number);
            seenPort = true;
        } else {
            return std::nullopt;
        }
    }
    if (!seenPort) {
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
    const std::optional<Args> args = parseArgs(argc, argv);
    if (!args) {
        return usage();
    }
    // A server that closes mid-request must not kill the client; the socket
    // also suppresses SIGPIPE itself where the OS allows.
    signal(SIGPIPE, SIG_IGN);
    std::variant<Connection, ClientError> opened = Connection::open(args->host, args->port);
    if (const ClientError* error = std::get_if<ClientError>(&opened)) {
        std::cerr << error->message << "\n";
        return error->code;
    }
    Connection& connection = std::get<Connection>(opened);
    return args->words.empty() ? runSession(connection) : runOne(connection, args->words);
}
