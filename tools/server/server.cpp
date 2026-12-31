#include "server.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <shared_mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <variant>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "auth.h"

namespace graphstore::server {

namespace {

// cmdUser and cmdStats (tools/cli/commands.cpp) read DurableNetwork::network()
// with no latch, so every command that changes the network holds the gate
// alone and no change runs while they read. A new mutating command joins
// this list. DurableNetwork already runs one writer at a time, so holding the
// gate alone for writes costs no write concurrency, and reads still share it.
// commit writes a whole transaction; rollback changes no store but is listed
// so the end of a transaction is ordered like its commit would be.
constexpr std::array<std::string_view, 6> kExclusiveCommands = {
    "add-user", "add-friend", "remove-friend", "checkpoint", "commit", "rollback"};

// A read-only follower takes changes from its leader only.
constexpr std::array<std::string_view, 6> kFollowerRefused = {
    "add-user", "add-friend", "remove-friend", "begin", "commit", "rollback"};

// post: a random epoch, never 0, which means 'not a leader'
std::uint64_t drawEpoch() {
    std::random_device device;
    std::uint64_t epoch = 0;
    while (epoch == 0) {
        epoch = (static_cast<std::uint64_t>(device()) << 32) ^ device();
    }
    return epoch;
}

// Inside an open transaction these only queue a change and read the
// committed state, so they share the gate like any read.
constexpr std::array<std::string_view, 3> kQueuedCommands = {"add-user", "add-friend",
                                                             "remove-friend"};

// load reads any path on the server's machine and echoes that file's
// diagnostics, and its holds-users check and replace are two steps that a
// concurrent write can split, so it is served only by the graphstore CLI.
constexpr const char* kLoadRefusal =
    "load: not served over the network; load the store with graphstore load before starting "
    "the server\n";

// An accept that fails for a reason poll cannot clear (EMFILE, ENFILE) leaves
// the listener readable, so the acceptor waits this long on the wake pipe
// alone before it tries again rather than spinning.
constexpr int kAcceptBackoffMs = 100;

// post: fd's O_NONBLOCK flag set to nonBlocking; false with errno set when
//       fcntl failed
bool setNonBlocking(int fd, bool nonBlocking) {
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0) {
        return false;
    }
    const int wanted = nonBlocking ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return wanted == flags || ::fcntl(fd, F_SETFL, wanted) == 0;
}

// A peer whose request broke the protocol gets this long to read the error
// frame before its socket is closed.
constexpr int kErrorLingerMs = 1000;

// The first byte a TLS client sends opens a handshake record.
constexpr unsigned char kTlsHandshakeRecord = 0x16;

// A plaintext client sends the four magic bytes and waits for the greeting,
// while a TLS handshake waits for a fifth byte of record header, so neither
// side would ever move; peeking at the first byte tells them apart.
// post: whether the first byte waiting on fd (within waitMs, -1 for no
//       limit, or until wakeFd is readable) is not a TLS handshake record
bool plaintextPeer(int fd, int wakeFd, int waitMs) {
    std::array<pollfd, 2> fds{};
    fds[0].fd = fd;
    fds[0].events = POLLIN;
    fds[1].fd = wakeFd;
    fds[1].events = POLLIN;
    int ready = -1;
    do {
        ready = ::poll(fds.data(), fds.size(), waitMs);
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0 || (fds[1].revents & POLLIN) != 0) {
        return false;
    }
    unsigned char first = 0;
    return ::recv(fd, &first, 1, MSG_PEEK) == 1 && first != kTlsHandshakeRecord;
}

// post: whether words names a command that changes the store; those hold the
//       gate alone because user and stats read network() without a latch. A
//       change queued in an open transaction changes nothing yet
bool needsExclusive(const std::vector<std::string>& words, bool txnOpen) {
    if (words.empty()) {
        return false;
    }
    if (txnOpen && std::find(kQueuedCommands.begin(), kQueuedCommands.end(), words[0]) !=
                       kQueuedCommands.end()) {
        return false;
    }
    return std::find(kExclusiveCommands.begin(), kExclusiveCommands.end(), words[0]) !=
           kExclusiveCommands.end();
}

// post: '<where>: <call>: <the text of errno>'
std::string systemError(const std::string& where, const char* call) {
    return where + ": " + call + ": " + std::strerror(errno);
}

// post: the listening socket for address, or -1 with the reason in error
int listenOn(const sockaddr_in& address, const std::string& where, std::string& error) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        error = systemError(where, "socket");
        return -1;
    }
    const int on = 1;
    const char* failed = nullptr;
    if (::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) != 0) {
        failed = "setsockopt";
    } else if (!setCloseOnExec(fd) || !setNonBlocking(fd, true)) {
        // Non-blocking, so an accept after poll never waits for a connection
        // that was reset and dropped from the queue in between, which BSD
        // kernels do; such an accept fails and run polls again.
        failed = "fcntl";
    } else if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        failed = "bind";
    } else if (::listen(fd, SOMAXCONN) != 0) {
        failed = "listen";
    }
    if (failed != nullptr) {
        error = systemError(where, failed);
        ::close(fd);
        return -1;
    }
    return fd;
}

}  // namespace

std::variant<std::unique_ptr<Server>, std::string> Server::start(cli::Session& session,
                                                                 const ServerOptions& options) {
    std::string error;
    const std::string where = options.host + ":" + std::to_string(options.port);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(options.port);
    if (::inet_pton(AF_INET, options.host.c_str(), &address.sin_addr) != 1) {
        return where + ": not an IPv4 address";
    }
    std::shared_ptr<TlsContext> tls;
    if (options.tls.serverEnabled()) {
        auto made = makeServerTls(options.tls);
        if (const auto* refused = std::get_if<std::string>(&made)) {
            return *refused;
        }
        tls = std::get<std::shared_ptr<TlsContext>>(made);
    }
    const int listenFd = listenOn(address, where, error);
    if (listenFd < 0) {
        return error;
    }
    sockaddr_in bound{};
    socklen_t boundSize = sizeof bound;
    std::array<int, 2> wake{-1, -1};
    const char* failed = nullptr;
    if (::getsockname(listenFd, reinterpret_cast<sockaddr*>(&bound), &boundSize) != 0) {
        failed = "getsockname";
    } else if (::pipe(wake.data()) != 0) {
        failed = "pipe";
    } else if (!setCloseOnExec(wake[0]) || !setCloseOnExec(wake[1])) {
        failed = "fcntl";
    }
    if (failed != nullptr) {
        error = systemError(where, failed);
        for (const int fd : {listenFd, wake[0], wake[1]}) {
            if (fd >= 0) {
                ::close(fd);
            }
        }
        return error;
    }
    return std::unique_ptr<Server>(
        new Server(session, options, listenFd, wake[0], wake[1], ntohs(bound.sin_port),
                   std::move(tls)));
}

Server::Server(cli::Session& session, const ServerOptions& options, int listenFd, int wakeRead,
               int wakeWrite, std::uint16_t port, std::shared_ptr<TlsContext> tls)
    : session_(session),
      options_(options),
      listenFd_(listenFd),
      wakeRead_(wakeRead),
      wakeWrite_(wakeWrite),
      port_(port),
      epoch_(options.leader ? drawEpoch() : 0),
      tls_(std::move(tls)) {}

Server::~Server() {
    stop();
    joinWorkers(true);
    for (const int fd : {listenFd_, wakeRead_, wakeWrite_}) {
        if (fd >= 0) {
            ::close(fd);
        }
    }
}

void Server::run() {
    bool backoff = false;
    while (true) {
        if (backoff) {
            pollfd wake{wakeRead_, POLLIN, 0};
            if (::poll(&wake, 1, kAcceptBackoffMs) > 0 && (wake.revents & POLLIN) != 0) {
                break;
            }
            backoff = false;
        }
        std::array<pollfd, 2> fds{};
        fds[0].fd = listenFd_;
        fds[0].events = POLLIN;
        fds[1].fd = wakeRead_;
        fds[1].events = POLLIN;
        const int ready = ::poll(fds.data(), fds.size(), -1);
        if (ready < 0 && errno != EINTR) {
            const std::string failure =
                systemError(options_.host + ":" + std::to_string(port_), "poll");
            // Without the wake byte the connection threads would wait for
            // their clients forever and the destructor's join with them, so
            // the server stops them before it reports the failure.
            stop();
            throw std::runtime_error(failure);
        }
        if (ready > 0 && (fds[1].revents & POLLIN) != 0) {
            break;
        }
        if (ready > 0 && (fds[0].revents & POLLIN) != 0) {
            backoff = !acceptOne();
        }
        joinWorkers(false);
    }
    ::close(listenFd_);
    listenFd_ = -1;
    joinWorkers(true);
}

void Server::stop() {
    if (stopping_.exchange(true)) {
        return;
    }
    const char byte = 's';
    while (::write(wakeWrite_, &byte, 1) < 0 && errno == EINTR) {
    }
}

// post: false when accept failed for a reason that leaves the listener
//       readable, so run backs off before it polls again; true otherwise
bool Server::acceptOne() {
    const int fd = ::accept(listenFd_, nullptr, nullptr);
    if (fd < 0) {
        const int failure = errno;
        // The listener is non-blocking: EAGAIN or EWOULDBLOCK means the
        // pending connection was reset and dropped before accept, and
        // ECONNABORTED or EINTR likewise leave nothing to report.
        if (failure == EAGAIN || failure == EWOULDBLOCK || failure == ECONNABORTED ||
            failure == EINTR) {
            return true;
        }
        if (failure != lastAcceptErrno_) {
            std::cerr << options_.host << ":" << port_ << ": accept: " << std::strerror(failure)
                      << "\n";
            lastAcceptErrno_ = failure;
        }
        return false;
    }
    lastAcceptErrno_ = 0;
    // BSD kernels give the accepted socket the listener's O_NONBLOCK; the
    // busy frame below is a blocking send, and serveConnection sets the mode
    // its stream needs.
    if (!setNonBlocking(fd, false) || !configureSocket(fd)) {
        const int failure = errno;
        std::cerr << options_.host << ":" << port_
                  << ": cannot configure an accepted socket: " << std::strerror(failure) << "\n";
        ::close(fd);
        return true;
    }
    bool full = false;
    {
        const std::lock_guard<std::mutex> lock(slotsMutex_);
        if (liveConnections_ >= options_.maxConnections) {
            full = true;
        } else {
            ++liveConnections_;
        }
    }
    if (full) {
        sendAll(fd, encodeResponse({kExitBusy, "",
                                    "busy: the server serves at most " +
                                        std::to_string(options_.maxConnections) +
                                        " connections\n"}));
        closeAfterReply(fd, wakeRead_, 0);
        ++busyRefused_;
        return true;
    }
    Worker& worker = workers_.emplace_back();
    try {
        worker.thread = std::thread(&Server::serveConnection, this, fd, &worker.done);
    } catch (const std::system_error& e) {
        std::cerr << options_.host << ":" << port_ << ": cannot start a connection thread: "
                  << e.what() << "\n";
        workers_.pop_back();
        ::close(fd);
        const std::lock_guard<std::mutex> lock(slotsMutex_);
        --liveConnections_;
        return true;
    }
    ++connectionsServed_;
    return true;
}

// post: fd served and closed, *done set and the connection's slot freed
void Server::serveConnection(int fd, std::atomic<bool>* done) {
    std::unique_ptr<Stream> stream;
    std::optional<int> lingerMs;
    // The plaintext check, the handshake, the magic, the greeting and the
    // auth line share one deadline set at accept, so a peer that never
    // finishes them holds the slot for at most one idle timeout, however it
    // spaces its bytes.
    const int idle = idleMs();
    const auto accepted = std::chrono::steady_clock::now();
    if (tls_ && plaintextPeer(fd, wakeRead_, idle)) {
        // A plaintext client reads this frame as its greeting and reports it.
        sendAll(fd, encodeResponse({kExitProtocol, "",
                                    "protocol: this server takes TLS connections only\n"}));
        lingerMs = kErrorLingerMs;
    } else if (tls_) {
        // The handshake gets only what is left of the idle timeout, so a
        // peer that never speaks TLS holds the thread at most as long as an
        // idle one; none left closes the connection at once.
        const int handshakeMs = msLeft(accepted, idle);
        if (handshakeMs != 0) {
            auto wrapped = wrapServer(fd, *tls_, wakeRead_, handshakeMs);
            if (auto* tlsStream = std::get_if<std::unique_ptr<Stream>>(&wrapped)) {
                stream = std::move(*tlsStream);
                const std::lock_guard<std::mutex> lock(tlsErrorMutex_);
                lastTlsError_.clear();
            } else if (!stopping_.load()) {
                reportTlsError(std::get<std::string>(wrapped));
            }
        }
    } else if (idle >= 0 && !setNonBlocking(fd, true)) {
        // A bounded send needs O_NONBLOCK (stream.h), and an unbounded one
        // would let a peer that stops reading hold the slot.
        std::cerr << options_.host << ":" << port_
                  << ": cannot make an accepted socket non-blocking: " << std::strerror(errno)
                  << "\n";
    } else {
        stream = std::make_unique<PlainStream>(fd);
    }
    if (stream) {
        lingerMs = converse(*stream, accepted);
        stream->close();
        stream.reset();
    }
    if (lingerMs) {
        closeAfterReply(fd, wakeRead_, *lingerMs);
    } else {
        ::close(fd);
    }
    done->store(true);
    const std::lock_guard<std::mutex> lock(slotsMutex_);
    --liveConnections_;
}

// The reason comes from this side's TLS library and handshake bounds, never
// from peer bytes. Digits are dropped from the dedupe key because a timeout
// names the milliseconds left, which differ on every silent peer.
void Server::reportTlsError(const std::string& reason) {
    std::string key;
    for (const char c : reason) {
        if (c < '0' || c > '9') {
            key += c;
        }
    }
    const std::lock_guard<std::mutex> lock(tlsErrorMutex_);
    if (key == lastTlsError_) {
        return;
    }
    lastTlsError_ = key;
    std::cerr << options_.host << ":" << port_ << ": TLS connection refused: " << reason << "\n";
}

std::uint32_t Server::idleSeconds() const {
    return std::min(options_.idleTimeoutSeconds, kMaxIdleTimeoutSeconds);
}

int Server::idleMs() const {
    const std::uint32_t seconds = idleSeconds();
    return seconds == 0 ? -1 : static_cast<int>(seconds) * 1000;
}

// The client is told why its next call fails, so it does not see a bare reset,
// and the close lingers 0 ms so the slot is free at once.
std::optional<int> Server::idleClose(Stream& stream) const {
    sendResponse(stream, {kExitProtocol, "",
                          "idle: no request for " + std::to_string(idleSeconds()) +
                              " seconds; connection closed\n"});
    return 0;
}

// The send gives up when the peer takes no byte for one idle timeout, and
// passes no wake fd, so stop() never cuts a frame a reading peer is taking.
IoResult Server::sendResponse(Stream& stream, const Response& response) const {
    return stream.sendAll(encodeResponse(response), -1, idleMs());
}

// post: the connection served until its peer leaves, stop(), the idle
//       timeout or a protocol error; the linger in milliseconds when an error
//       frame was sent, so the caller lets the peer read it before the socket
//       closes, nothing when the socket can close at once
std::optional<int> Server::converse(Stream& stream,
                                    std::chrono::steady_clock::time_point accepted) {
    std::optional<int> refused;
    if (!greet(stream, refused, accepted)) {
        return refused;
    }
    return serveRequests(stream);
}

bool Server::greet(Stream& stream, std::optional<int>& linger,
                   std::chrono::steady_clock::time_point accepted) {
    const int idleMs = this->idleMs();
    std::string magic;
    const IoResult opened =
        stream.readExactWithin(kMagic.size(), wakeRead_, magic, accepted, idleMs);
    if (opened == IoResult::TimedOut) {
        linger = idleClose(stream);
        return false;
    }
    if (opened != IoResult::Ok) {
        return false;
    }
    if (magic != std::string(kMagic.begin(), kMagic.end())) {
        sendResponse(stream, {kExitProtocol, "", "protocol: bad magic\n"});
        linger = kErrorLingerMs;
        return false;
    }
    // The greeting says whether a token is needed, so a client without one
    // fails fast with a clear message.
    const std::string greeting = options_.token.empty()
                                     ? "graphstore_server protocol=1\n"
                                     : "graphstore_server protocol=1 auth=token\n";
    if (sendResponse(stream, {cli::kExitOk, greeting, ""}) != IoResult::Ok) {
        return false;
    }
    if (!options_.token.empty() && !authenticate(stream, accepted, idleMs)) {
        linger = kErrorLingerMs;
        return false;
    }
    return true;
}

std::optional<int> Server::serveRequests(Stream& stream) {
    const int idleMs = this->idleMs();
    // Destroyed with this frame, so a transaction the peer left open is
    // rolled back however the connection ends.
    cli::TxnState txn;
    std::string payload;
    std::uint32_t length = 0;
    while (true) {
        const IoResult read =
            readFrame(stream, kMaxRequestBytes, wakeRead_, payload, length, idleMs);
        if (read == IoResult::TimedOut) {
            return idleClose(stream);
        }
        if (read == IoResult::TooLarge) {
            sendResponse(stream, {kExitProtocol, "",
                                  "protocol: request of " + std::to_string(length) +
                                      " bytes is above the cap of " +
                                      std::to_string(kMaxRequestBytes) + "\n"});
            return kErrorLingerMs;
        }
        if (read != IoResult::Ok) {
            return std::nullopt;
        }
        // From here the connection carries the replication stream, which the
        // request idle timeout does not cover and which ends with a plain
        // close.
        // Decided on the first word as answer() splits it, so a request that
        // answer would read as repl-follow is never told this server is not a
        // leader.
        const std::vector<std::string> words = cli::splitWords(payload);
        if (options_.leader && !words.empty() && words[0] == "repl-follow") {
            streamToFollower(stream, session_, epoch_, payload, wakeRead_,
                             options_.replSendTimeoutMs, snapshotSlot_);
            ++requestsServed_;
            return std::nullopt;
        }
        // The response is built in full before it is sent and the send is
        // not interrupted by stop(), so no peer that keeps reading ever reads
        // half a frame; a peer that takes no byte for one idle timeout is
        // closed mid-frame, which frees its slot.
        if (sendResponse(stream, answer(payload, txn)) != IoResult::Ok) {
            return std::nullopt;
        }
        ++requestsServed_;
    }
}

// A refused or missing token gets the same frame, so a client learns
// nothing about how close its guess was; the request text, the token
// included, is never written to stdout or stderr.
bool Server::authenticate(Stream& stream, std::chrono::steady_clock::time_point accepted,
                          int idleMs) {
    std::string payload;
    std::uint32_t length = 0;
    const IoResult read =
        readFrameWithin(stream, kMaxRequestBytes, wakeRead_, payload, length, accepted, idleMs);
    std::vector<std::string> words =
        read == IoResult::Ok ? cli::splitWords(payload) : std::vector<std::string>{};
    const bool ok =
        words.size() == 2 && words[0] == "auth" && tokensEqual(words[1], options_.token);
    wipeSecret(payload);
    for (std::string& word : words) {
        wipeSecret(word);
    }
    if (read != IoResult::Ok && read != IoResult::TooLarge) {
        return false;
    }
    if (!ok) {
        sendResponse(stream, {kExitProtocol, "", "auth: refused\n"});
        return false;
    }
    ++requestsServed_;
    return sendResponse(stream, {cli::kExitOk, "auth ok\n", ""}) == IoResult::Ok;
}

// post: the response to one request line: the load, repl-follow and
//       follower write refusals (code 2) and role, which are answered first
//       in any state; otherwise the runner's code, stdout and stderr, run
//       under the gate, or code kExitStore with the cause while the graph
//       handle is broken, so every read and checkpoint gets that
Response Server::answer(const std::string& line, cli::TxnState& txn) {
    const std::vector<std::string> words = cli::splitWords(line);
    if (std::optional<Response> early = answerFirst(words)) {
        return *std::move(early);
    }
    std::ostringstream out;
    std::ostringstream err;
    Response response;
    // A broken handle answers its queries from an emptied graph, which a
    // client cannot tell from a real answer, so the cause is answered
    // instead. Checked under the gate, which a Follower apply holds alone,
    // so the state cannot change before the command runs.
    const auto run = [&] {
        const storage::Status broken = session_.net.brokenStatus();
        if (!broken.ok()) {
            err << broken.message() << "\n";
            return cli::kExitStore;
        }
        return runGuarded(words, txn, out, err);
    };
    // The gate is released before the send, so a slow reader never holds
    // other requests back.
    if (needsExclusive(words, txn.txn.has_value())) {
        const std::unique_lock<storage::SharedLatch> hold(gate_);
        response.code = run();
    } else {
        const std::shared_lock<storage::SharedLatch> hold(gate_);
        response.code = run();
    }
    response.out = out.str();
    response.err = err.str();
    // Every client refuses a frame above kMaxResponseBytes, and a payload
    // above 4 GiB would wrap the u32 length, so the cause is answered instead.
    const std::uint64_t payloadBytes = 5 + static_cast<std::uint64_t>(response.out.size()) +
                                       response.err.size();
    if (payloadBytes > kMaxResponseBytes) {
        return Response{kExitProtocol, "",
                        "protocol: response of " + std::to_string(payloadBytes) +
                            " bytes is above the cap of " + std::to_string(kMaxResponseBytes) +
                            "\n"};
    }
    return response;
}

std::optional<Response> Server::answerFirst(const std::vector<std::string>& words) const {
    if (!words.empty() && words[0] == "load") {
        return Response{cli::kExitUsage, "", kLoadRefusal};
    }
    if (!words.empty() && words[0] == "auth") {
        return Response{cli::kExitUsage, "",
                        options_.token.empty()
                            ? "auth: the server takes no token\n"
                            : "auth: this connection is already authenticated\n"};
    }
    if (!words.empty() && words[0] == "repl-follow") {
        return Response{cli::kExitUsage, "", "repl-follow: this server is not a leader\n"};
    }
    if (words.size() == 1 && words[0] == "role") {
        return Response{cli::kExitOk, roleLine() + "\n", ""};
    }
    if (!options_.followHost.empty() && !words.empty() &&
        std::find(kFollowerRefused.begin(), kFollowerRefused.end(), words[0]) !=
            kFollowerRefused.end()) {
        return Response{cli::kExitUsage, "",
                        "refused: this server is a read-only follower of " +
                            options_.followHost + ":" + std::to_string(options_.followPort) +
                            "\n"};
    }
    return std::nullopt;
}

std::string Server::roleLine() const {
    if (follower_ != nullptr) {
        const FollowerStatus status = follower_->status();
        return "role=follower leader=" + status.leader +
               " applied_lsn=" + std::to_string(status.appliedLsn) +
               " connected=" + (status.connected ? "yes" : "no") +
               " snapshots=" + std::to_string(status.snapshots) +
               " epoch=" + (status.connected ? epochText(status.epoch) : std::string("-")) +
               " broken=" + (status.broken || !session_.net.brokenStatus().ok() ? "yes" : "no");
    }
    if (options_.leader) {
        return "role=leader epoch=" + epochText(epoch_) +
               " next_lsn=" + std::to_string(session_.net.nextLsn());
    }
    return "role=standalone";
}

// A command that throws is a failed command, as in the graphstore shell: its
// stdout so far is kept, and the connection answers the next request.
int Server::runGuarded(const std::vector<std::string>& words, cli::TxnState& txn,
                       std::ostream& out, std::ostream& err) {
    try {
        bool handled = false;
        const int code = cli::runTxnLine(txn, session_, words, out, err, handled);
        if (handled) {
            return code;
        }
        return options_.runner(session_, words, out, err);
    } catch (const std::exception& e) {
        err << e.what() << "\n";
        return cli::kExitStore;
    }
}

// post: every finished connection thread joined, or with all every one
void Server::joinWorkers(bool all) {
    for (auto it = workers_.begin(); it != workers_.end();) {
        if (all || it->done.load()) {
            if (it->thread.joinable()) {
                it->thread.join();
            }
            it = workers_.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace graphstore::server
