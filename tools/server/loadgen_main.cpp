// graphstore_loadgen: drives a running graphstore_server from several
// connections at once.
//
//   graphstore_loadgen info
//   graphstore_loadgen run [--host H] --port P --mode read|mixed --clients C
//                      --requests N --seed S
//   graphstore_loadgen writer [--host H] --port P --clients W --seed S --ack-log F
//
// run: C connections (1 to 63) each send N/C requests (N a multiple of C)
// and time each one from before the send to after the decoded response. Read
// mode alternates 'friends <id>' and 'user <id>' with ids drawn from the seed
// plus the client's index, uniform over the users the store held at the
// start. Mixed mode makes every tenth request a write between the client's
// own new users (the pairing rule below) and the rest reads. It prints one
// line 'run mode= clients= requests= errors= elapsed_us= rps= min_ns=
// median_ns= p99_ns= max_ns=', with the median the lower middle value and
// p99 the nearest-rank percentile in integer arithmetic (bench_stats.h).
//
// writer: W connections (1 to 63) write by the pairing rule until the server
// goes away, and append one line per acknowledged change to F: 'user <id>
// <name>' or 'friend <a> <b>'. Names are 'k9 w<i> n<k>', so two rounds
// write the same names; --seed is required and checked (run and writer
// share parseTarget) but does not change the writer's writes. A user lost
// in one round can therefore get its id back in a later round under the
// same name and look present. The kill -9 loop (net_kill9_loop.sh), which
// kills the server under the writer, re-verifies every earlier round's ack
// file after each round, so the lossy round fails before that can happen.
//
// Pairing rule: a client keeps its own users created by an acknowledged
// add-user and not yet befriended. With two or more it befriends the two
// newest and drops both; otherwise it adds a user. add-friend on an existing
// pair is a store refusal, and pairing only fresh users of one client never
// repeats a pair, so every write must succeed and a failed one is a real
// error.
//
// Exit codes: 0 done with no failed request; 1 a request failed or, for run,
// the store holds no users; 2 usage or an ack log that cannot be opened; 6 a
// connection cannot be opened or, for run, the server's stats cannot be read.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iostream>
#include <latch>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <signal.h>

#include "bench_data.h"
#include "bench_stats.h"
#include "client.h"
#include "protocol.h"

namespace {

using graphstore::benchdata::parseWhole;
using graphstore::server::ClientError;
using graphstore::server::Connection;
using graphstore::server::kMaxPort;
using graphstore::server::Response;
using Clock = std::chrono::steady_clock;

constexpr int kExitFailed = 1;
constexpr int kExitUsage = 2;
// The server's default cap is 64 connections. A run closes its stats
// connection before the workers connect, but the server may not have seen that
// close yet, so 63 workers always fit.
constexpr std::uint64_t kMaxClients = 63;
// Every tenth request of a mixed run is a write.
constexpr std::uint64_t kWriteEvery = 10;

// post: the usage lines on stderr and kExitUsage
int usage() {
    std::cerr << "usage: graphstore_loadgen run [--host H] --port P --mode read|mixed --clients C "
                 "--requests N --seed S\n"
                 "       graphstore_loadgen writer [--host H] --port P --clients W --seed S "
                 "--ack-log F\n"
                 "       graphstore_loadgen info\n";
    return kExitUsage;
}

using Flags = std::map<std::string, std::string>;

// post: the '--flag value' pairs of argv from index 2 on, each one of
//       allowed and given once; nothing otherwise
std::optional<Flags> parseFlags(int argc, char** argv, const std::vector<std::string>& allowed) {
    if (argc % 2 != 0) {
        return std::nullopt;
    }
    Flags flags;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        if (std::find(allowed.begin(), allowed.end(), flag) == allowed.end() ||
            !flags.emplace(flag, argv[i + 1]).second) {
            return std::nullopt;
        }
    }
    return flags;
}

struct Target {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    std::uint64_t clients = 0;
    std::uint64_t seed = 0;
};

// post: host, port, clients and seed from flags, every one but --host
//       required, clients 1 to kMaxClients; nothing otherwise
std::optional<Target> parseTarget(const Flags& flags) {
    Target target;
    const auto host = flags.find("--host");
    if (host != flags.end()) {
        if (!graphstore::server::isIpv4Literal(host->second)) {
            return std::nullopt;
        }
        target.host = host->second;
    }
    const auto port = flags.find("--port");
    const auto clients = flags.find("--clients");
    const auto seed = flags.find("--seed");
    if (port == flags.end() || clients == flags.end() || seed == flags.end()) {
        return std::nullopt;
    }
    const std::optional<std::uint64_t> portValue = parseWhole(port->second);
    const std::optional<std::uint64_t> clientsValue = parseWhole(clients->second);
    const std::optional<std::uint64_t> seedValue = parseWhole(seed->second);
    if (!portValue || *portValue > kMaxPort || !clientsValue || *clientsValue == 0 ||
        *clientsValue > kMaxClients || !seedValue) {
        return std::nullopt;
    }
    target.port = static_cast<std::uint16_t>(*portValue);
    target.clients = *clientsValue;
    target.seed = *seedValue;
    return target;
}

// post: one connection per client, opened in order; nothing after the first
//       failure's message on stderr
std::optional<std::vector<Connection>> openAll(const Target& target, std::uint64_t count) {
    std::vector<Connection> connections;
    for (std::uint64_t i = 0; i < count; ++i) {
        std::variant<Connection, ClientError> opened = Connection::open(target.host, target.port);
        if (const ClientError* error = std::get_if<ClientError>(&opened)) {
            std::cerr << error->message << "\n";
            return std::nullopt;
        }
        connections.push_back(std::move(std::get<Connection>(opened)));
    }
    return connections;
}

// post: the response to line, or nothing with the error's message in error
std::optional<Response> callOnce(Connection& connection, const std::string& line,
                                 std::string& error) {
    std::variant<Response, ClientError> answer = connection.call(line);
    if (const ClientError* failed = std::get_if<ClientError>(&answer)) {
        error = failed->message;
        return std::nullopt;
    }
    return std::move(std::get<Response>(answer));
}

// One write chosen by the pairing rule and what its acknowledgement logs.
struct Write {
    std::string line;
    bool addsUser = false;
    std::string name;
    std::size_t a = 0;
    std::size_t b = 0;
};

// The pairing rule for one client.
class OwnUsers {
public:
    explicit OwnUsers(std::string prefix) : prefix_(std::move(prefix)) {}

    // post: add-friend of the two newest unpaired users, which leave the
    //       list, when there are two; otherwise add-user of a fresh name
    Write next() {
        Write write;
        if (unpaired_.size() >= 2) {
            write.a = unpaired_[unpaired_.size() - 2];
            write.b = unpaired_.back();
            unpaired_.resize(unpaired_.size() - 2);
            write.line = "add-friend " + std::to_string(write.a) + " " + std::to_string(write.b);
            return write;
        }
        write.addsUser = true;
        write.name = prefix_ + " n" + std::to_string(created_++);
        write.line = "add-user " + write.name + " 1990 10001";
        return write;
    }

    // post: the ack log line of a code 0 answer out to write, with a new
    //       user's id added to the list; nothing when out lacks the 'added'
    //       line the command prints (tools/cli/commands.cpp)
    std::optional<std::string> acknowledge(const Write& write, const std::string& out) {
        if (!write.addsUser) {
            const std::string want = "added friendship a=" + std::to_string(write.a) +
                                     " b=" + std::to_string(write.b) + "\n";
            if (out != want) {
                return std::nullopt;
            }
            return "friend " + std::to_string(write.a) + " " + std::to_string(write.b);
        }
        const std::string added = "added user id=";
        if (out.rfind(added, 0) != 0) {
            return std::nullopt;
        }
        const std::optional<std::uint64_t> id =
            parseWhole(out.substr(added.size(), out.find('\n') - added.size()));
        if (!id) {
            return std::nullopt;
        }
        unpaired_.push_back(static_cast<std::size_t>(*id));
        return "user " + std::to_string(*id) + " " + write.name;
    }

private:
    std::string prefix_;
    std::uint64_t created_ = 0;
    std::vector<std::size_t> unpaired_;
};

// --- run -------------------------------------------------------------------

enum class Mode { Read, Mixed };

struct RunArgs {
    Target target;
    Mode mode = Mode::Read;
    std::uint64_t requests = 0;
};

// post: the run flags, requests a nonzero multiple of clients; nothing for
//       any other argv
std::optional<RunArgs> parseRun(int argc, char** argv) {
    const std::optional<Flags> flags = parseFlags(
        argc, argv, {"--host", "--port", "--mode", "--clients", "--requests", "--seed"});
    if (!flags) {
        return std::nullopt;
    }
    const std::optional<Target> target = parseTarget(*flags);
    const auto mode = flags->find("--mode");
    const auto requests = flags->find("--requests");
    if (!target || mode == flags->end() || requests == flags->end()) {
        return std::nullopt;
    }
    RunArgs args;
    args.target = *target;
    if (mode->second == "read") {
        args.mode = Mode::Read;
    } else if (mode->second == "mixed") {
        args.mode = Mode::Mixed;
    } else {
        return std::nullopt;
    }
    const std::optional<std::uint64_t> value = parseWhole(requests->second);
    if (!value || *value == 0 || *value % target->clients != 0) {
        return std::nullopt;
    }
    args.requests = *value;
    return args;
}

// post: the users= value of the store's stats line, through a connection
//       closed before this returns; nothing after a message on stderr
std::optional<std::uint64_t> storeUsers(const Target& target) {
    std::optional<std::vector<Connection>> control = openAll(target, 1);
    if (!control) {
        return std::nullopt;
    }
    std::string error;
    const std::optional<Response> stats = callOnce(control->front(), "stats", error);
    const std::string prefix = "stats users=";
    if (!stats || stats->code != 0 || stats->out.rfind(prefix, 0) != 0) {
        std::cerr << "graphstore_loadgen: stats failed: " << (stats ? stats->err : error) << "\n";
        return std::nullopt;
    }
    const std::string rest = stats->out.substr(prefix.size());
    return parseWhole(rest.substr(0, rest.find(' ')));
}

struct ClientRun {
    std::vector<std::uint64_t> samples;
    std::uint64_t errors = 0;
};

// pre: users > 0
// post: requests/clients requests sent one at a time after start opens, with
//       one latency sample each; a missing, failed or unexpected answer
//       counts in result.errors
void runClient(Connection& connection, const RunArgs& args, std::uint64_t index,
               std::uint64_t users, std::latch& start, ClientRun& result) {
    std::mt19937_64 rng(args.target.seed + index);
    std::uniform_int_distribution<std::uint64_t> pick(0, users - 1);
    OwnUsers own("lg c" + std::to_string(index));
    const std::uint64_t count = args.requests / args.target.clients;
    result.samples.reserve(count);
    start.arrive_and_wait();
    for (std::uint64_t i = 0; i < count; ++i) {
        std::optional<Write> write;
        std::string line;
        if (args.mode == Mode::Mixed && i % kWriteEvery == kWriteEvery - 1) {
            write = own.next();
            line = write->line;
        } else {
            line = (i % 2 == 0 ? "friends " : "user ") + std::to_string(pick(rng));
        }
        std::string error;
        const auto started = Clock::now();
        const std::optional<Response> response = callOnce(connection, line, error);
        result.samples.push_back(graphstore::benchstats::nanosBetween(started, Clock::now()));
        if (!response || response->code != 0 ||
            (write && !own.acknowledge(*write, response->out))) {
            ++result.errors;
        }
    }
}

// post: after the clients ran, the run line on stdout and 0, or kExitFailed
//       when a request failed. Before any run line: kExitFailed when the store
//       holds no users, kExitProtocol when the server cannot be reached or
//       asked for its stats
int run(const RunArgs& args) {
    const std::optional<std::uint64_t> users = storeUsers(args.target);
    if (!users) {
        return graphstore::server::kExitProtocol;
    }
    if (*users == 0) {
        std::cerr << "graphstore_loadgen: the store holds no users to read\n";
        return kExitFailed;
    }
    std::optional<std::vector<Connection>> connections = openAll(args.target, args.target.clients);
    if (!connections) {
        return graphstore::server::kExitProtocol;
    }
    std::vector<ClientRun> results(args.target.clients);
    // The workers and this thread pass the latch together, so the wall time
    // starts as the first request can go out.
    std::latch start(static_cast<std::ptrdiff_t>(args.target.clients + 1));
    std::vector<std::thread> threads;
    for (std::uint64_t i = 0; i < args.target.clients; ++i) {
        threads.emplace_back(runClient, std::ref((*connections)[i]), std::cref(args), i, *users,
                             std::ref(start), std::ref(results[i]));
    }
    start.arrive_and_wait();
    const auto started = Clock::now();
    for (std::thread& thread : threads) {
        thread.join();
    }
    const std::uint64_t elapsedUs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count());
    std::vector<std::uint64_t> samples;
    std::uint64_t errors = 0;
    for (const ClientRun& result : results) {
        samples.insert(samples.end(), result.samples.begin(), result.samples.end());
        errors += result.errors;
    }
    const graphstore::benchstats::Summary summary = graphstore::benchstats::summarize(samples);
    // A run of N requests cannot take 0 microseconds over a socket; the
    // guard only keeps the division defined.
    const std::uint64_t rps = args.requests * 1000000 / std::max<std::uint64_t>(elapsedUs, 1);
    std::cout << "run mode=" << (args.mode == Mode::Read ? "read" : "mixed")
              << " clients=" << args.target.clients << " requests=" << args.requests
              << " errors=" << errors << " elapsed_us=" << elapsedUs << " rps=" << rps
              << " min_ns=" << summary.min << " median_ns=" << summary.median
              << " p99_ns=" << summary.p99 << " max_ns=" << summary.max << "\n";
    return errors == 0 ? 0 : kExitFailed;
}

// --- writer ----------------------------------------------------------------

// The acknowledged changes, one line each. A line is written with one write
// and flushed under the mutex, so a reader after a kill never sees half a
// line from this process.
class AckLog {
public:
    explicit AckLog(const std::string& path) : out_(path, std::ios::app) {}
    bool isOpen() const { return out_.is_open(); }

    // post: line and a line end appended and flushed; false when the write
    //       failed
    bool append(const std::string& line) {
        const std::string text = line + "\n";
        const std::lock_guard<std::mutex> lock(mutex_);
        out_.write(text.data(), static_cast<std::streamsize>(text.size()));
        out_.flush();
        return static_cast<bool>(out_);
    }

    // post: one 'writer error <line>: <reason>' line on stderr
    void error(const std::string& line, std::string reason) {
        while (!reason.empty() && reason.back() == '\n') {
            reason.pop_back();
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        std::cerr << "writer error " << line << ": " << reason << std::endl;
    }

private:
    std::mutex mutex_;
    std::ofstream out_;
};

struct WriterArgs {
    Target target;
    std::string ackLog;
};

// post: the writer flags, --ack-log not empty; nothing for any other argv
std::optional<WriterArgs> parseWriter(int argc, char** argv) {
    const std::optional<Flags> flags =
        parseFlags(argc, argv, {"--host", "--port", "--clients", "--seed", "--ack-log"});
    if (!flags) {
        return std::nullopt;
    }
    const std::optional<Target> target = parseTarget(*flags);
    const auto ackLog = flags->find("--ack-log");
    if (!target || ackLog == flags->end() || ackLog->second.empty()) {
        return std::nullopt;
    }
    return WriterArgs{*target, ackLog->second};
}

struct Tally {
    std::atomic<std::uint64_t> users{0};
    std::atomic<std::uint64_t> friendships{0};
    std::atomic<bool> failed{false};
};

// Writes until the connection fails, which is how a kill -9 of the server
// ends it, or until any writer saw a refused write.
void writeUntilGone(Connection& connection, std::uint64_t index, AckLog& log, Tally& tally) {
    OwnUsers own("k9 w" + std::to_string(index));
    while (!tally.failed.load()) {
        const Write write = own.next();
        std::string error;
        const std::optional<Response> response = callOnce(connection, write.line, error);
        if (!response) {
            return;
        }
        if (response->code != 0) {
            log.error(write.line, response->err);
            tally.failed = true;
            return;
        }
        const std::optional<std::string> ack = own.acknowledge(write, response->out);
        if (!ack) {
            log.error(write.line, "unexpected answer " + response->out);
            tally.failed = true;
            return;
        }
        if (!log.append(*ack)) {
            log.error(write.line, "cannot append to the ack log");
            tally.failed = true;
            return;
        }
        ++(write.addsUser ? tally.users : tally.friendships);
    }
}

// post: every writer ended and the acknowledged counts on stdout; 0, or
//       kExitFailed when a write was refused, answered unexpectedly or could
//       not be logged. kExitUsage when the ack log cannot be opened,
//       kExitProtocol when a connection cannot be opened
int writer(const WriterArgs& args) {
    // Opened before any connection, so the kill -9 loop always finds the file.
    AckLog log(args.ackLog);
    if (!log.isOpen()) {
        std::cerr << "graphstore_loadgen: cannot open ack log " << args.ackLog << "\n";
        return kExitUsage;
    }
    std::optional<std::vector<Connection>> connections = openAll(args.target, args.target.clients);
    if (!connections) {
        return graphstore::server::kExitProtocol;
    }
    Tally tally;
    std::vector<std::thread> threads;
    for (std::uint64_t i = 0; i < args.target.clients; ++i) {
        threads.emplace_back(writeUntilGone, std::ref((*connections)[i]), i, std::ref(log),
                             std::ref(tally));
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    std::cout << "writer acked_users=" << tally.users.load()
              << " acked_friendships=" << tally.friendships.load() << "\n";
    return tally.failed.load() ? kExitFailed : 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "info") {
        return graphstore::benchdata::printInfo();
    }
    if (argc < 2) {
        return usage();
    }
    // The writer's server is killed mid-request by design; a send to it must
    // fail, not kill this process.
    signal(SIGPIPE, SIG_IGN);
    const std::string mode = argv[1];
    if (mode == "run") {
        const std::optional<RunArgs> args = parseRun(argc, argv);
        return args ? run(*args) : usage();
    }
    if (mode == "writer") {
        const std::optional<WriterArgs> args = parseWriter(argc, argv);
        return args ? writer(*args) : usage();
    }
    return usage();
}
