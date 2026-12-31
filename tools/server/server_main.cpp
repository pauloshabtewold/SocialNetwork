// graphstore_server: serves one GraphStore store to other processes over TCP
// with the GSP1 protocol (protocol.h).
//
//   graphstore_server info
//   graphstore_server <store> [--host H] [--port P] [--max-connections N]
//                     [--idle-timeout S] [--leader] [--follow-host H --follow-port P]
//                     [--checkpoint-records C] [--token-file F] [--allow-plaintext-auth]
//                     [--tls-cert F --tls-key F] [--follow-token-file F] [--follow-tls-ca F]
//
// H is an IPv4 literal (default the loopback address), P a port from 0 to
// 65535 (default 0, a port the kernel chooses), N from 1 to
// kMaxConnectionsFlag (default 64), S
// whole seconds from 0 to 86400 a connection may wait between requests
// (default 300, 0 for no limit). C, from 1 to kMaxCheckpointRecords, is the
// log record count at which a write first checkpoints the store (default
// DurableOptions::checkpointRecords); a checkpoint resets the log, so a
// follower behind it needs a snapshot. --leader serves repl-follow to followers;
// --follow-host and --follow-port make a read-only follower of that leader
// (replication.h). A follower store is created with graphstore load first;
// the first subscribe replaces its content with a snapshot of the leader.
// --token-file makes every client send the token in that file first
// (auth.h); a token is refused over plaintext unless --allow-plaintext-auth
// is given. --tls-cert and --tls-key serve TLS, in a build configured with
// -DGRAPHSTORE_TLS=ON only. --follow-token-file and --follow-tls-ca are the
// same for a follower's connection to its leader.
// Once it accepts connections the server prints one line
// 'listening host=<H> port=<p> max_connections=<N>' with the bound port.
// SIGINT or SIGTERM stops it: it finishes the requests in flight, prints
// 'stopped connections=<c> requests=<r>' and closes the store.
//
// A store that has <store>.replica is a follower store: without
// --follow-host the server refuses to start on it.
//
// Exit codes: 0 stopped by a signal, 2 usage or a bad argument, a follower
// store without --follow-host, a refused token file, a token over plaintext
// without --allow-plaintext-auth or a TLS flag in a build without TLS, 4 a
// store
// error (no store at the path, a lost data file, a store another process
// holds, a failed close) or a failed poll on the listener, reported as a store
// error because the store is already open and is closed on that path, 6 the
// address cannot be bound or listened on, TLS refuses the certificate or
// key file, the stop signals cannot be blocked, or a follower cannot start
// its replication thread; that last exit comes after the listening line.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <variant>

#include <signal.h>

#include "auth.h"
#include "bench_data.h"
#include "commands.h"
#include "db/durable_network.h"
#include "protocol.h"
#include "server.h"
#include "storage/status.h"
#include "tls_stream.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::cli::kExitOk;
using graphstore::cli::kExitStore;
using graphstore::cli::kExitUsage;
using graphstore::cli::Session;
using graphstore::server::kExitProtocol;
using graphstore::server::kMaxIdleTimeoutSeconds;
using graphstore::server::kMaxPort;
using graphstore::server::Server;
using graphstore::server::ServerOptions;

// The largest --checkpoint-records: a log of that many records of full page
// images is already far larger than any store this program serves, so a
// larger value buys nothing.
constexpr std::uint64_t kMaxCheckpointRecords = 1ULL << 32;

// The server starts one thread per connection, so the largest
// --max-connections bounds the threads and stacks a connection flood can make;
// 4096 is far above what the load test needs.
constexpr std::uint64_t kMaxConnectionsFlag = 4096;

struct Args {
    std::string store;
    ServerOptions server;
    // --checkpoint-records, when given.
    std::optional<std::uint64_t> checkpointRecords;
    std::string tokenFile;
    std::string followTokenFile;
    bool allowPlaintextAuth = false;
    graphstore::server::FollowerOptions follower;
    // A flag beyond --host, --port, --max-connections and --idle-timeout was
    // given, so the settings line is printed.
    bool roleFlags = false;
};

// post: the usage line on stderr and kExitUsage
int usage() {
    std::cerr << "usage: graphstore_server <store> [--host H] [--port P] [--max-connections N]"
                 " [--idle-timeout S] [--leader] [--follow-host H --follow-port P]"
                 " [--checkpoint-records C] [--token-file F] [--allow-plaintext-auth]"
                 " [--tls-cert F --tls-key F] [--follow-token-file F] [--follow-tls-ca F]"
                 " | info\n"
                 "  N is 1 to " << kMaxConnectionsFlag << " (default 64)\n";
    return kExitUsage;
}

// post: whether flag takes value and value is valid for it, with args set
bool applyValueFlag(Args& args, const std::string& flag, const std::string& value) {
    const std::optional<std::uint64_t> number = graphstore::benchdata::parseWhole(value);
    if (flag == "--host" && graphstore::server::isIpv4Literal(value)) {
        args.server.host = value;
    } else if (flag == "--port" && number && *number <= kMaxPort) {
        args.server.port = static_cast<std::uint16_t>(*number);
    } else if (flag == "--max-connections" && number && *number >= 1 &&
               *number <= kMaxConnectionsFlag) {
        args.server.maxConnections = static_cast<std::size_t>(*number);
    } else if (flag == "--idle-timeout" && number && *number <= kMaxIdleTimeoutSeconds) {
        // Bounded here, before any port is bound, so S * 1000 always fits
        // the int poll timeout.
        args.server.idleTimeoutSeconds = static_cast<std::uint32_t>(*number);
    } else if (flag == "--follow-host" && graphstore::server::isIpv4Literal(value)) {
        args.server.followHost = value;
        args.roleFlags = true;
    } else if (flag == "--follow-port" && number && *number >= 1 && *number <= kMaxPort) {
        args.server.followPort = static_cast<std::uint16_t>(*number);
        args.roleFlags = true;
    } else if (flag == "--checkpoint-records" && number && *number >= 1 &&
               *number <= kMaxCheckpointRecords) {
        args.checkpointRecords = *number;
    } else if (!value.empty() && (flag == "--token-file" || flag == "--tls-cert" ||
                                  flag == "--tls-key" || flag == "--follow-token-file" ||
                                  flag == "--follow-tls-ca")) {
        (flag == "--token-file"          ? args.tokenFile
         : flag == "--tls-cert"          ? args.server.tls.certFile
         : flag == "--tls-key"           ? args.server.tls.keyFile
         : flag == "--follow-token-file" ? args.followTokenFile
                                         : args.follower.tls.caFile) = value;
        args.roleFlags = true;
    } else {
        return false;
    }
    return true;
}

// post: --follow-host and --follow-port both or neither, and not with
//       --leader; --tls-cert and --tls-key both or neither;
//       --follow-token-file and --follow-tls-ca only with --follow-host
bool flagsConsistent(const std::set<std::string>& seen, const Args& args) {
    const bool following = seen.contains("--follow-host");
    return following == seen.contains("--follow-port") && !(following && args.server.leader) &&
           seen.contains("--tls-cert") == seen.contains("--tls-key") &&
           (following ||
            (!seen.contains("--follow-token-file") && !seen.contains("--follow-tls-ca")));
}

// post: the store and each flag given at most once with a valid value, the
//       valueless flags (--leader, --allow-plaintext-auth) on their own and every other flag with
//       the word after it as its value, and the flags consistent
//       (flagsConsistent); nothing for any other argv, which the caller
//       reports as usage
std::optional<Args> parseArgs(int argc, char** argv) {
    if (argc < 2) {
        return std::nullopt;
    }
    Args args;
    args.store = argv[1];
    std::set<std::string> seen;
    for (int i = 2; i < argc;) {
        const std::string flag = argv[i];
        if (!seen.insert(flag).second) {
            return std::nullopt;
        }
        if (flag == "--leader" || flag == "--allow-plaintext-auth") {
            (flag == "--leader" ? args.server.leader : args.allowPlaintextAuth) = true;
            args.roleFlags = true;
            i += 1;
            continue;
        }
        if (i + 1 >= argc || !applyValueFlag(args, flag, argv[i + 1])) {
            return std::nullopt;
        }
        i += 2;
    }
    if (!flagsConsistent(seen, args)) {
        return std::nullopt;
    }
    return args;
}

// post: the token of file loaded into token; false after its error line,
//       which names the file and never its content
bool loadToken(const std::string& file, std::string& token) {
    if (file.empty()) {
        return true;
    }
    auto loaded = graphstore::server::loadTokenFile(file);
    if (loaded.index() == 1) {
        std::cerr << "graphstore_server: " << std::get<1>(loaded) << "\n";
        return false;
    }
    token = std::move(std::get<0>(loaded));
    return true;
}

// A token is refused over plaintext before any socket exists, so no token
// crosses a plaintext connection by accident; the message names both ways
// forward.
// post: kExitOk when the TLS and token flags may run, else kExitUsage after
//       the line that says why
int checkSecurityFlags(Args& args) {
    if ((args.server.tls.serverEnabled() || args.follower.tls.clientEnabled()) &&
        !graphstore::server::tlsBuilt()) {
        std::cerr << "graphstore_server: " << graphstore::server::kTlsNotBuilt << "\n";
        return kExitUsage;
    }
    if (!args.allowPlaintextAuth) {
        if (!args.tokenFile.empty() && !args.server.tls.serverEnabled()) {
            std::cerr << "graphstore_server: refused: --token-file sends the token in plaintext;"
                         " use TLS (--tls-cert/--tls-key, built with -DGRAPHSTORE_TLS=ON) or"
                         " pass --allow-plaintext-auth\n";
            return kExitUsage;
        }
        if (!args.followTokenFile.empty() && !args.follower.tls.clientEnabled()) {
            std::cerr << "graphstore_server: refused: --follow-token-file sends the token in"
                         " plaintext; use TLS (--follow-tls-ca, built with -DGRAPHSTORE_TLS=ON)"
                         " or pass --allow-plaintext-auth\n";
            return kExitUsage;
        }
    }
    if (!loadToken(args.tokenFile, args.server.token) ||
        !loadToken(args.followTokenFile, args.follower.token)) {
        return kExitUsage;
    }
    return kExitOk;
}

// An asynchronous signal handler may call almost nothing, so the signals are
// blocked in every thread and this thread takes them with sigwait, from
// where it can call stop() like any other code.
void waitForStop(sigset_t signals, Server* server) {
    int received = 0;
    if (sigwait(&signals, &received) != 0) {
        std::cerr << "graphstore_server: sigwait failed; stopping\n";
    }
    server->stop();
}

// post: the role a server with options runs as
std::string roleName(const ServerOptions& options) {
    if (options.leader) {
        return "leader";
    }
    return options.followHost.empty() ? "standalone" : "follower";
}

// post: the listening line and, with settingsLine, the settings line on
//       stdout, each flushed
void printStartLines(std::uint16_t port, const ServerOptions& options, bool settingsLine) {
    // Scripts and tests read the port from this line, so it is flushed
    // before the first connection can be answered.
    std::cout << "listening host=" << options.host << " port=" << port
              << " max_connections=" << options.maxConnections << std::endl;
    // Only for the role flags, so a default run prints exactly the one line
    // the locked server tests match.
    if (settingsLine) {
        std::cout << "settings idle_timeout_s=" << options.idleTimeoutSeconds
                  << " role=" << roleName(options)
                  << " auth=" << (options.token.empty() ? "off" : "token")
                  << " tls=" << (options.tls.serverEnabled() ? "on" : "off") << std::endl;
    }
}

// post: the server run on session until SIGINT or SIGTERM and its stopped
//       line printed; kExitProtocol when it cannot listen or the follower
//       cannot start, kExitStore when run threw
int serve(Session& session, const ServerOptions& options,
          const graphstore::server::FollowerOptions& followerOptions, bool settingsLine,
          const sigset_t& signals) {
    std::variant<std::unique_ptr<Server>, std::string> started = Server::start(session, options);
    if (const std::string* error = std::get_if<std::string>(&started)) {
        std::cerr << *error << "\n";
        return kExitProtocol;
    }
    Server& server = *std::get<std::unique_ptr<Server>>(started);
    printStartLines(server.port(), options, settingsLine);
    std::optional<graphstore::server::Follower> follower;
    if (!options.followHost.empty()) {
        follower.emplace(server, session.storePath, options.followHost, options.followPort,
                         followerOptions);
        server.attachFollower(&*follower);
        try {
            follower->start();
        } catch (const std::exception& e) {
            std::cerr << "graphstore_server: cannot start the follower: " << e.what() << "\n";
            return kExitProtocol;
        }
    }
    std::thread stopper(waitForStop, signals, &server);
    int code = kExitOk;
    try {
        server.run();
    } catch (const std::exception& e) {
        std::cerr << "graphstore_server: " << e.what() << "\n";
        code = kExitStore;
        // The stopper waits only for these signals, so one is sent to it.
        pthread_kill(stopper.native_handle(), SIGTERM);
    }
    stopper.join();
    if (follower) {
        follower->stop();
    }
    std::cout << "stopped connections=" << server.connectionsServed()
              << " requests=" << server.requestsServed() << std::endl;
    return code;
}

// post: the stop signals blocked in this thread and every thread it starts;
//       false after the error line when they cannot be
bool blockStopSignals(sigset_t& stopSignals) {
    // A client that leaves mid-response must not kill the server; the sockets
    // also suppress SIGPIPE themselves where the OS allows, because the
    // library runs inside the gtest process too, which must not set
    // process-wide signal state.
    signal(SIGPIPE, SIG_IGN);
    // A shell starts a background job with SIGINT ignored, and an ignored
    // signal is dropped before sigwait can take it, so both get their default
    // action back; blocking them below keeps that action from ever running.
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    // Blocked before any thread starts, so every thread inherits the mask and
    // only the stopper's sigwait receives them.
    sigemptyset(&stopSignals);
    sigaddset(&stopSignals, SIGINT);
    sigaddset(&stopSignals, SIGTERM);
    if (pthread_sigmask(SIG_BLOCK, &stopSignals, nullptr) != 0) {
        std::cerr << "graphstore_server: cannot block SIGINT and SIGTERM\n";
        return false;
    }
    return true;
}

// post: kExitOk when the store at args may be opened for this role, else the
//       exit code after the line that says why
int checkStore(const Args& args) {
    // A store with <store>.replica takes changes only from its leader, and a
    // server without --follow-host would take local writes (a transaction's
    // begin and commit, among others) and make it diverge, so it is refused
    // before the store is opened. Promoting a follower means removing the
    // marker first.
    if (args.server.followHost.empty() &&
        graphstore::cli::pathPresent(graphstore::cli::replicaPathFor(args.store))) {
        std::cerr << "graphstore_server: refused: " << graphstore::cli::replicaPathFor(args.store)
                  << " marks a read-only follower store; start it with --follow-host and"
                     " --follow-port, or remove the marker to promote it\n";
        return kExitUsage;
    }
    // The CLI's checks run first, with its messages; the open then refuses
    // to create, so a store removed after the check is reported, never
    // recreated empty.
    return graphstore::cli::checkStoreForOpen(args.store, std::cerr);
}

// post: the store opened, served until a stop signal and closed; serve's
//       code, or kExitStore when the open or the close failed
int openAndServe(const Args& args, const sigset_t& stopSignals) {
    graphstore::storage::DurableOptions storeOptions;
    storeOptions.createIfMissing = false;
    if (args.checkpointRecords) {
        storeOptions.checkpointRecords = *args.checkpointRecords;
    }
    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableNetwork::open(args.store, storeOptions);
    const std::uint64_t openUs = graphstore::benchdata::microsSince(started);
    if (!opened.ok()) {
        if (opened.status().code() == graphstore::storage::StatusCode::NotFound) {
            std::cerr << graphstore::cli::noStoreLine(args.store);
        } else {
            std::cerr << opened.status().message() << "\n";
        }
        return kExitStore;
    }
    DurableNetwork& net = *opened.value();
    Session session{args.store, net, openUs};
    // The store is closed on every path, so its flock is released before the
    // process exits.
    const int code = serve(session, args.server, args.follower, args.roleFlags, stopSignals);
    const graphstore::storage::Status closed = net.close();
    if (!closed.ok()) {
        std::cerr << closed.message() << "\n";
        return kExitStore;
    }
    return code;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "info") {
        return graphstore::benchdata::printInfo();
    }
    std::optional<Args> args = parseArgs(argc, argv);
    if (!args) {
        return usage();
    }
    const int security = checkSecurityFlags(*args);
    if (security != kExitOk) {
        return security;
    }
    sigset_t stopSignals;
    if (!blockStopSignals(stopSignals)) {
        return kExitProtocol;
    }
    const int checked = checkStore(*args);
    if (checked != kExitOk) {
        return checked;
    }
    return openAndServe(*args, stopSignals);
}
