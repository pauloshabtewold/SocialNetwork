// graphstore_server: serves one GraphStore store to other processes over TCP
// with the GSP1 protocol (protocol.h).
//
//   graphstore_server info
//   graphstore_server <store> [--host H] [--port P] [--max-connections N]
//                     [--idle-timeout S]
//
// H is an IPv4 literal (default the loopback address), P a port from 0 to
// 65535 (default 0, a port the kernel chooses), N at least 1 (default 64), S
// whole seconds from 0 to 86400 a connection may wait between requests
// (default 300, 0 for no limit).
// Once it accepts connections the server prints one line
// 'listening host=<H> port=<p> max_connections=<N>' with the bound port.
// SIGINT or SIGTERM stops it: it finishes the requests in flight, prints
// 'stopped connections=<c> requests=<r>' and closes the store.
//
// Exit codes: 0 stopped by a signal, 2 usage or a bad argument, 4 a store
// error (no store at the path, a lost data file, a store another process
// holds, a failed close) or a failed poll on the listener, reported as a store
// error because the store is already open and is closed on that path, 6 the
// address cannot be bound or listened on, or the stop signals cannot be
// blocked.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <variant>

#include <signal.h>

#include "bench_data.h"
#include "commands.h"
#include "db/durable_network.h"
#include "protocol.h"
#include "server.h"
#include "storage/status.h"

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

struct Args {
    std::string store;
    ServerOptions server;
};

// post: the usage line on stderr and kExitUsage
int usage() {
    std::cerr << "usage: graphstore_server <store> [--host H] [--port P] [--max-connections N]"
                 " [--idle-timeout S] | info\n";
    return kExitUsage;
}

// post: the store and each flag given at most once with a valid value;
//       nothing for any other argv, which the caller reports as usage
std::optional<Args> parseArgs(int argc, char** argv) {
    if (argc < 2 || argc % 2 != 0) {
        return std::nullopt;
    }
    Args args;
    args.store = argv[1];
    bool seenHost = false;
    bool seenPort = false;
    bool seenMax = false;
    bool seenIdle = false;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::string value = argv[i + 1];
        const std::optional<std::uint64_t> number = graphstore::benchdata::parseWhole(value);
        if (flag == "--host" && !seenHost && graphstore::server::isIpv4Literal(value)) {
            args.server.host = value;
            seenHost = true;
        } else if (flag == "--port" && !seenPort && number && *number <= kMaxPort) {
            args.server.port = static_cast<std::uint16_t>(*number);
            seenPort = true;
        } else if (flag == "--max-connections" && !seenMax && number && *number >= 1) {
            args.server.maxConnections = static_cast<std::size_t>(*number);
            seenMax = true;
        } else if (flag == "--idle-timeout" && !seenIdle && number &&
                   *number <= kMaxIdleTimeoutSeconds) {
            // Bounded here, before any port is bound, so S * 1000 always
            // fits the int poll timeout.
            args.server.idleTimeoutSeconds = static_cast<std::uint32_t>(*number);
            seenIdle = true;
        } else {
            return std::nullopt;
        }
    }
    return args;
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

// post: the server run on session until SIGINT or SIGTERM and its stopped
//       line printed; kExitProtocol when it cannot listen, kExitStore when
//       run threw
int serve(Session& session, const ServerOptions& options, const sigset_t& signals) {
    std::variant<std::unique_ptr<Server>, std::string> started = Server::start(session, options);
    if (const std::string* error = std::get_if<std::string>(&started)) {
        std::cerr << *error << "\n";
        return kExitProtocol;
    }
    Server& server = *std::get<std::unique_ptr<Server>>(started);
    // Scripts and tests read the port from this line, so it is flushed
    // before the first connection can be answered.
    std::cout << "listening host=" << options.host << " port=" << server.port()
              << " max_connections=" << options.maxConnections << std::endl;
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
    std::cout << "stopped connections=" << server.connectionsServed()
              << " requests=" << server.requestsServed() << std::endl;
    return code;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "info") {
        return graphstore::benchdata::printInfo();
    }
    const std::optional<Args> args = parseArgs(argc, argv);
    if (!args) {
        return usage();
    }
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
    sigset_t stopSignals;
    sigemptyset(&stopSignals);
    sigaddset(&stopSignals, SIGINT);
    sigaddset(&stopSignals, SIGTERM);
    if (pthread_sigmask(SIG_BLOCK, &stopSignals, nullptr) != 0) {
        std::cerr << "graphstore_server: cannot block SIGINT and SIGTERM\n";
        return kExitProtocol;
    }

    // The CLI's checks run first, with its messages; the open then refuses
    // to create, so a store removed after the check is reported, never
    // recreated empty.
    const int checked = graphstore::cli::checkStoreForOpen(args->store, std::cerr);
    if (checked != kExitOk) {
        return checked;
    }
    graphstore::storage::DurableOptions storeOptions;
    storeOptions.createIfMissing = false;
    const auto started = std::chrono::steady_clock::now();
    auto opened = DurableNetwork::open(args->store, storeOptions);
    const std::uint64_t openUs = graphstore::benchdata::microsSince(started);
    if (!opened.ok()) {
        if (opened.status().code() == graphstore::storage::StatusCode::NotFound) {
            std::cerr << graphstore::cli::noStoreLine(args->store);
        } else {
            std::cerr << opened.status().message() << "\n";
        }
        return kExitStore;
    }
    DurableNetwork& net = *opened.value();
    Session session{args->store, net, openUs};
    // The store is closed on every path, so its flock is released before the
    // process exits.
    const int code = serve(session, args->server, stopSignals);
    const graphstore::storage::Status closed = net.close();
    if (!closed.ok()) {
        std::cerr << closed.message() << "\n";
        return kExitStore;
    }
    return code;
}
