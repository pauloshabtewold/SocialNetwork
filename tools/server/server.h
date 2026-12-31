#ifndef GRAPHSTORE_TOOLS_SERVER_SERVER_H
#define GRAPHSTORE_TOOLS_SERVER_SERVER_H

// graphstore_server_core's server: one TCP listener that turns each request
// frame into one graphstore CLI command on an open store, so every network
// answer is the CLI answer for the same line.
//
// Threads: one acceptor (the thread that calls run) and one thread per
// connection, at most maxConnections at once; a connection over the cap gets
// one busy frame and is closed. A connection's slot is freed by its own
// thread as it exits, so a closed slot is reusable at once. A connection that
// sends no bytes for idleTimeoutSeconds while the server waits for its next
// request gets one code 6 frame 'idle: no request for <S> seconds;
// connection closed' and is closed, which frees its slot. Before that, the
// TLS handshake, the magic, the greeting and the auth line together get one
// idleTimeoutSeconds from accept, however the peer spaces its bytes, and a
// response the peer takes no byte of for idleTimeoutSeconds is abandoned and
// the connection closed. So with the timeout on, an abandoned, trickling or
// stalled client holds a slot for a bounded time, though enough of them can
// still fill every slot. stop() writes one
// byte to a wake pipe that is never drained; the acceptor and every
// connection thread poll it beside their socket, so one write wakes all of
// them, while a request already inside the runner finishes and its response
// is sent whole to a peer that reads it. Each socket is closed only by the
// thread that owns it.
//
// Each connection has its own transaction state (cli::TxnState), kept by its
// thread and not in the shared Session: begin, the queued changes and
// rollback are that connection's alone, and an open transaction is rolled
// back when its connection ends for any reason, the idle timeout and stop()
// included.
//
// Lock order: the server gate, then the DurableNetwork latch, then the
// store latch. The gate is taken once per request around the whole runner
// call and never inside a DurableNetwork call. SharedLatch is not recursive
// and prefers writers, so taking the gate under a lower latch can deadlock
// against a writer waiting on the gate.
//
// Replication (replication.h): with leader set, a 'repl-follow' request hands
// its connection to streamToFollower, which keeps the connection's slot and
// is outside the request idle timeout. With followHost set the server is a
// read-only follower: the changes and transaction lines are refused, and a
// Follower thread applies the leader's stream. gate(), session() and
// attachFollower exist for that thread only.
//
// Not copyable or movable: connection threads point at it.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "commands.h"
#include "protocol.h"
#include "replication.h"
#include "stream.h"
#include "tls_stream.h"
#include "txn_shell.h"
#include "storage/shared_latch.h"

namespace graphstore::server {

using Runner = int (*)(cli::Session&, const std::vector<std::string>&, std::ostream&,
                       std::ostream&);

struct ServerOptions {
    // Loopback by default: authentication and TLS are opt-in, so the server
    // stays off the network unless the operator names an address.
    std::string host = "127.0.0.1";
    // 0 lets the kernel choose, so parallel tests and scripts never collide;
    // they read the port from port().
    std::uint16_t port = 0;
    // Room for 16 load clients plus control connections, with a bounded
    // number of thread stacks.
    std::size_t maxConnections = 64;
    // Tests set a runner that throws, to reach the code 4 path no real
    // command reaches on demand; the programs never set it.
    Runner runner = cli::runCommand;
    // 300 s outlasts every server test and an interactive client session
    // while still reclaiming abandoned slots; 0 waits without limit. The
    // programs cap it at kMaxIdleTimeoutSeconds.
    std::uint32_t idleTimeoutSeconds = 300;
    // Serve repl-follow to followers.
    bool leader = false;
    // When set, a read-only follower of this leader address.
    std::string followHost;
    std::uint16_t followPort = 0;
    // How long a send to a follower may make no progress before the stream
    // is dropped; no program flag sets it, tests lower it.
    int replSendTimeoutMs = kReplSendTimeoutMs;
    // When set, the greeting says auth=token and the first request of every
    // connection must be 'auth <token>' (auth.h); the programs load it from
    // a file only.
    std::string token;
    // With certFile and keyFile, every connection is TLS (tls_stream.h).
    TlsConfig tls;
};

// One day: idleTimeoutSeconds * 1000 must fit the int poll timeout, which a
// 32-bit int holds up to 2147483 s, and a longer limit frees nothing an
// operator would wait for.
inline constexpr std::uint32_t kMaxIdleTimeoutSeconds = 86400;

class Server {
public:
    // post: a server bound and listening on options.host and options.port,
    //       or a line naming host, port and the system error, or naming the
    //       certificate or key file TLS refused
    static std::variant<std::unique_ptr<Server>, std::string> start(cli::Session& session,
                                                                     const ServerOptions& options);

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    Server(Server&&) = delete;
    Server& operator=(Server&&) = delete;

    // post: stop() called, every connection thread joined and every fd of
    //       the server closed
    ~Server();

    // post: the bound port
    std::uint16_t port() const { return port_; }

    // post: connections served until stop(); returns after the listener is
    //       closed and every connection thread joined. Throws
    //       std::runtime_error naming host, port and the system error when
    //       poll on the listener fails, after calling stop(); the destructor
    //       then joins the connection threads
    void run();

    // post: run and every connection wake up and end; safe from any thread
    //       and more than once. It does not interrupt a send, so run returns
    //       only after a peer that stopped reading a large response reads on,
    //       goes away or, with the idle timeout on, takes no byte for one
    //       idle timeout
    void stop();

    // The request gate, for the Follower thread: it holds the gate alone
    // around each apply and never takes it under a DurableNetwork or store
    // latch, which keeps the lock order above.
    storage::SharedLatch& gate() noexcept { return gate_; }
    // The session the Follower applies to.
    cli::Session& session() noexcept { return session_; }
    // The leader epoch drawn at start; 0 when not a leader.
    std::uint64_t epoch() const noexcept { return epoch_; }
    // pre: called before run()
    // post: the role line reports follower's status; nullptr reports the
    //       standalone or leader role
    void attachFollower(const Follower* follower) { follower_ = follower; }

    std::uint64_t connectionsServed() const { return connectionsServed_.load(); }
    std::uint64_t requestsServed() const { return requestsServed_.load(); }
    std::uint64_t busyRefused() const { return busyRefused_.load(); }

private:
    struct Worker {
        std::thread thread;
        std::atomic<bool> done{false};
    };

    Server(cli::Session& session, const ServerOptions& options, int listenFd, int wakeRead,
           int wakeWrite, std::uint16_t port, std::shared_ptr<TlsContext> tls);

    bool acceptOne();
    void serveConnection(int fd, std::atomic<bool>* done);
    std::optional<int> converse(Stream& stream, std::chrono::steady_clock::time_point accepted);
    // post: true once the magic was read, the greeting sent and, with a
    //       server token, the auth line accepted, all within one idle
    //       timeout of accepted; on false linger holds what converse returns
    bool greet(Stream& stream, std::optional<int>& linger,
               std::chrono::steady_clock::time_point accepted);
    // post: the requests after the greeting served; what converse returns
    std::optional<int> serveRequests(Stream& stream);
    // post: the idle close frame sent; the linger converse returns for it
    std::optional<int> idleClose(Stream& stream) const;
    // post: what Stream::sendAll returns for the frame of response, TimedOut
    //       once the peer took no byte for one idle timeout
    IoResult sendResponse(Stream& stream, const Response& response) const;
    // post: whether the first request on stream was 'auth <token>' with the
    //       server's token, after the auth answer was sent; on false the
    //       refusal was sent and the caller lingers before the close
    bool authenticate(Stream& stream, std::chrono::steady_clock::time_point accepted, int idleMs);
    Response answer(const std::string& line, cli::TxnState& txn);
    // post: the response to words that is answered first in any state (load,
    //       auth, repl-follow, role and the follower write refusals); nothing
    //       for words the runner takes
    std::optional<Response> answerFirst(const std::vector<std::string>& words) const;
    std::string roleLine() const;
    // post: reason on stderr unless it matches, digits aside, the last one
    //       reported
    void reportTlsError(const std::string& reason);
    // post: the idle timeout in seconds, capped at kMaxIdleTimeoutSeconds;
    //       0 when it is off
    std::uint32_t idleSeconds() const;
    // post: the idle timeout in ms for one wait, -1 when it is off
    int idleMs() const;
    int runGuarded(const std::vector<std::string>& words, cli::TxnState& txn, std::ostream& out,
                   std::ostream& err);
    void joinWorkers(bool all);

    cli::Session& session_;
    const ServerOptions options_;
    int listenFd_;
    const int wakeRead_;
    const int wakeWrite_;
    const std::uint16_t port_;
    const std::uint64_t epoch_;
    const std::shared_ptr<TlsContext> tls_;
    const Follower* follower_ = nullptr;

    // storage::SharedLatch, not std::shared_mutex: glibc's rwlock prefers
    // readers, so writers could starve on the Linux CI while macOS behaves
    // otherwise; SharedLatch prefers writers on both.
    storage::SharedLatch gate_;
    // Held by the one leader stream that builds and sends a snapshot.
    std::mutex snapshotSlot_;

    std::atomic<bool> stopping_{false};
    std::mutex slotsMutex_;
    std::size_t liveConnections_ = 0;
    // Touched only by the thread in run and by the destructor.
    std::list<Worker> workers_;
    // The errno of the accept failure last reported, 0 after an accept that
    // succeeded, so a failure that repeats is reported once. Run thread only.
    int lastAcceptErrno_ = 0;
    // The last TLS handshake failure reported, without its digits, cleared by
    // a handshake that succeeded, so a failure that repeats is reported once.
    // Connection threads share it.
    std::mutex tlsErrorMutex_;
    std::string lastTlsError_;

    std::atomic<std::uint64_t> connectionsServed_{0};
    std::atomic<std::uint64_t> requestsServed_{0};
    std::atomic<std::uint64_t> busyRefused_{0};
};

}  // namespace graphstore::server

#endif
