#include "client.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "auth.h"
#include "commands.h"

namespace graphstore::server {

namespace {

// post: text without its line ends, so an error frame's stderr becomes one
//       message line
std::string oneLine(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    return text;
}

// A busy or error frame is one short line, so a plaintext reply to a TLS
// client larger than this is no GSP1 answer worth reading; the cap keeps a
// peer from sizing a large buffer with four bytes.
constexpr std::uint32_t kMaxPlainReplyBytes = 4096;

// post: Ok with n bytes of fd in out; TimedOut once timeoutMs (-1 for no
//       limit) has passed since start, however the bytes trickle in; Woken
//       when wakeFd (-1 for none) is readable; Closed at end of stream; Error
//       with errno set otherwise
IoResult readExactWithin(int fd, std::size_t n, int wakeFd,
                         std::chrono::steady_clock::time_point start, int timeoutMs,
                         std::string& out) {
    out.assign(n, '\0');
    std::size_t got = 0;
    while (got < n) {
        int wait = -1;
        if (timeoutMs >= 0) {
            const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
            if (spent >= timeoutMs) {
                return IoResult::TimedOut;
            }
            wait = static_cast<int>(timeoutMs - spent);
        }
        std::array<pollfd, 2> fds{};
        fds[0].fd = fd;
        fds[0].events = POLLIN;
        fds[1].fd = wakeFd;
        fds[1].events = POLLIN;
        const int ready = ::poll(fds.data(), wakeFd >= 0 ? 2 : 1, wait);
        if (ready < 0 && errno != EINTR) {
            return IoResult::Error;
        }
        if (ready <= 0) {
            continue;
        }
        if (wakeFd >= 0 && (fds[1].revents & POLLIN) != 0) {
            return IoResult::Woken;
        }
        const ssize_t r = ::recv(fd, out.data() + got, n - got, 0);
        if (r > 0) {
            got += static_cast<std::size_t>(r);
        } else if (r == 0) {
            return IoResult::Closed;
        } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
            return IoResult::Error;
        }
    }
    return IoResult::Ok;
}

// A plain connect blocks until the kernel gives up, so a bounded one sets
// O_NONBLOCK, waits for the socket to turn writable in poll beside wakeFd and
// reads the result from SO_ERROR, then clears O_NONBLOCK again for the
// blocking frame I/O after it.
// post: 0 once fd is connected, else the errno; ETIMEDOUT after timeoutMs,
//       ECANCELED when wakeFd turned readable first
int connectBounded(int fd, const sockaddr_in& address, int timeoutMs, int wakeFd) {
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        return errno;
    }
    int result = 0;
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        result = errno;
    }
    if (result == EINPROGRESS || result == EINTR) {
        std::array<pollfd, 2> fds{};
        fds[0].fd = fd;
        fds[0].events = POLLOUT;
        fds[1].fd = wakeFd;
        fds[1].events = POLLIN;
        int ready = -1;
        do {
            ready = ::poll(fds.data(), wakeFd >= 0 ? 2 : 1, timeoutMs);
        } while (ready < 0 && errno == EINTR);
        if (ready < 0) {
            result = errno;
        } else if (ready == 0) {
            result = ETIMEDOUT;
        } else if (wakeFd >= 0 && (fds[1].revents & POLLIN) != 0) {
            result = ECANCELED;
        } else {
            socklen_t length = sizeof result;
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &result, &length) != 0) {
                result = errno;
            }
        }
    }
    if (result == 0 && ::fcntl(fd, F_SETFL, flags) != 0) {
        result = errno;
    }
    return result;
}

// post: fd connected to address, within timeoutMs and wakeFd when either is
//       set; the error naming where otherwise
std::optional<ClientError> connectSocket(int fd, const sockaddr_in& address,
                                         const std::string& where, int timeoutMs, int wakeFd) {
    if (timeoutMs < 0 && wakeFd < 0) {
        if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
            return ClientError{kExitProtocol, where + ": connect: " + std::strerror(errno)};
        }
    } else if (const int failed = connectBounded(fd, address, timeoutMs, wakeFd); failed != 0) {
        if (failed == ETIMEDOUT) {
            return ClientError{kExitProtocol, where + ": connect: no answer for " +
                                                  std::to_string(timeoutMs) + " ms"};
        }
        if (failed == ECANCELED) {
            return ClientError{kExitProtocol, where + ": stopped while connecting"};
        }
        return ClientError{kExitProtocol, where + ": connect: " + std::strerror(failed)};
    }
    if (!configureSocket(fd)) {
        return ClientError{kExitProtocol,
                           where + ": cannot configure the socket: " + std::strerror(errno)};
    }
    return std::nullopt;
}

// The server answered in plaintext GSP1 before any handshake: a busy frame at
// its connection cap, or an error frame from a server without TLS. It is read
// and reported as a plaintext client would report it. The whole read, length
// and payload, gets one handshakeTimeoutMs from here, and its size is capped
// by kMaxPlainReplyBytes.
// post: the error that reply amounts to, refused being the handshake's reason
ClientError readPlaintextRefusal(int fd, const ClientOptions& options, const std::string& where,
                                 const std::string& refused) {
    const auto detected = std::chrono::steady_clock::now();
    const int limitMs = options.handshakeTimeoutMs;
    std::string prefix;
    std::string payload;
    std::uint32_t length = 0;
    IoResult read = readExactWithin(fd, 4, options.wakeFd, detected, limitMs, prefix);
    if (read == IoResult::Ok) {
        for (const char byte : prefix) {
            length = (length << 8) | static_cast<unsigned char>(byte);
        }
        read = length > kMaxPlainReplyBytes
                   ? IoResult::TooLarge
                   : readExactWithin(fd, length, options.wakeFd, detected, limitMs, payload);
    }
    if (read == IoResult::TooLarge) {
        return ClientError{kExitProtocol, where + ": " + refused + ": a reply of " +
                                              std::to_string(length) +
                                              " bytes is above the cap of " +
                                              std::to_string(kMaxPlainReplyBytes)};
    }
    if (read == IoResult::TimedOut) {
        return ClientError{kExitProtocol, where + ": " + refused + ": no whole reply for " +
                                              std::to_string(options.handshakeTimeoutMs) +
                                              " ms"};
    }
    const std::optional<Response> plain =
        read == IoResult::Ok ? decodeResponse(payload) : std::nullopt;
    if (!plain) {
        return ClientError{kExitProtocol, where + ": " + refused};
    }
    if (plain->code == kExitBusy) {
        return ClientError{kExitBusy, oneLine(plain->err)};
    }
    return ClientError{kExitProtocol, where + ": " + refused + ": " + oneLine(plain->err)};
}

}  // namespace

std::variant<Connection, ClientError> Connection::open(const std::string& host,
                                                      std::uint16_t port) {
    return open(host, port, ClientOptions{});
}

std::variant<Connection, ClientError> Connection::open(const std::string& host,
                                                      std::uint16_t port, int timeoutMs,
                                                      int wakeFd) {
    ClientOptions options;
    options.timeoutMs = timeoutMs;
    options.wakeFd = wakeFd;
    return open(host, port, options);
}

std::variant<Connection, ClientError> Connection::open(const std::string& host,
                                                      std::uint16_t port,
                                                      const ClientOptions& options) {
    const std::string where = host + ":" + std::to_string(port);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1) {
        return ClientError{kExitProtocol, where + ": not an IPv4 address"};
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return ClientError{kExitProtocol, where + ": socket: " + std::strerror(errno)};
    }
    // Owns fd from here, so every early return closes it.
    Connection connection(fd, where);
    std::optional<ClientError> failed =
        connectSocket(fd, address, where, options.timeoutMs, options.wakeFd);
    if (!failed && options.tls.clientEnabled()) {
        failed = connection.startTls(host, options);
    }
    if (!failed) {
        failed = connection.greet(options.timeoutMs, options.wakeFd, !options.token.empty());
    }
    if (!failed && !options.token.empty()) {
        failed = connection.sendAuth(options.token, options.timeoutMs, options.wakeFd);
    }
    if (failed) {
        return *std::move(failed);
    }
    return connection;
}

std::optional<ClientError> Connection::startTls(const std::string& host,
                                                const ClientOptions& options) {
    auto context = makeClientTls(options.tls);
    if (const auto* refused = std::get_if<std::string>(&context)) {
        return ClientError{kExitProtocol, where_ + ": " + *refused};
    }
    auto wrapped = wrapClient(fd_, *std::get<std::shared_ptr<TlsContext>>(context), host,
                              options.wakeFd, options.handshakeTimeoutMs);
    if (const auto* refused = std::get_if<std::string>(&wrapped)) {
        if (*refused != kTlsPlaintextReply) {
            return ClientError{kExitProtocol, where_ + ": " + *refused};
        }
        return readPlaintextRefusal(fd_, options, where_, *refused);
    }
    stream_ = std::move(std::get<std::unique_ptr<Stream>>(wrapped));
    return std::nullopt;
}

std::optional<ClientError> Connection::greet(int timeoutMs, int wakeFd, bool haveToken) {
    if (stream_->sendAll(std::string(kMagic.begin(), kMagic.end())) != IoResult::Ok) {
        return ClientError{kExitProtocol, where_ + ": send: " + std::strerror(errno)};
    }
    ClientError error;
    const std::optional<Response> greeting = receive(error, timeoutMs, wakeFd);
    if (!greeting) {
        return error;
    }
    if (greeting->code == kExitBusy) {
        return ClientError{kExitBusy, oneLine(greeting->err)};
    }
    if (greeting->code == kExitProtocol) {
        return ClientError{kExitProtocol, where_ + ": " + oneLine(greeting->err)};
    }
    if (greeting->code != 0) {
        return ClientError{kExitProtocol,
                           where_ + ": bad greeting with code " + std::to_string(greeting->code)};
    }
    // Stop before the first request: without this the request would be read
    // as the auth attempt and answered 'auth: refused', which reads like a
    // wrong token (and in stdin mode would use up the first command line).
    if (!haveToken) {
        // splitWords keeps '\n' in a word, so the greeting's line end goes first.
        std::string line = greeting->out;
        if (!line.empty() && line.back() == '\n') {
            line.pop_back();
        }
        for (const std::string& word : cli::splitWords(line)) {
            if (word == "auth=token") {
                return ClientError{kExitProtocol,
                                   where_ + ": the server needs a token (--token-file)"};
            }
        }
    }
    return std::nullopt;
}

// The token goes only into this frame, which no program prints. The auth line
// and its encoded frame are wiped once sent; token itself is the caller's
// copy and is not touched.
std::optional<ClientError> Connection::sendAuth(const std::string& token, int timeoutMs,
                                                int wakeFd) {
    std::string line = "auth " + token;
    std::string frame = encodeRequest(line);
    wipeSecret(line);
    const IoResult sent = stream_->sendAll(frame);
    wipeSecret(frame);
    if (sent != IoResult::Ok) {
        return ClientError{kExitProtocol, where_ + ": send: " + std::strerror(errno)};
    }
    ClientError error;
    const std::optional<Response> auth = receive(error, timeoutMs, wakeFd);
    if (!auth) {
        return error;
    }
    if (auth->code != 0) {
        return ClientError{kExitProtocol, where_ + ": " + oneLine(auth->err)};
    }
    return std::nullopt;
}

Connection::Connection(int fd, std::string where)
    : fd_(fd), stream_(std::make_unique<PlainStream>(fd)), where_(std::move(where)) {}

Connection::Connection(Connection&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)),
      stream_(std::move(other.stream_)),
      where_(std::move(other.where_)) {}

Connection& Connection::operator=(Connection&& other) noexcept {
    if (this != &other) {
        closeAll();
        fd_ = std::exchange(other.fd_, -1);
        stream_ = std::move(other.stream_);
        where_ = std::move(other.where_);
    }
    return *this;
}

Connection::~Connection() {
    closeAll();
}

void Connection::closeAll() {
    if (stream_) {
        stream_->close();
        stream_.reset();
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

std::variant<Response, ClientError> Connection::call(const std::string& line) {
    if (stream_->sendAll(encodeRequest(line)) != IoResult::Ok) {
        return ClientError{kExitProtocol, where_ + ": send: " + std::strerror(errno)};
    }
    ClientError error;
    std::optional<Response> response = receive(error);
    if (!response) {
        return error;
    }
    return std::move(*response);
}

std::optional<ClientError> Connection::send(const std::string& line) {
    if (stream_->sendAll(encodeRequest(line)) != IoResult::Ok) {
        return ClientError{kExitProtocol, where_ + ": send: " + std::strerror(errno)};
    }
    return std::nullopt;
}

std::variant<Response, ClientError> Connection::receive(int timeoutMs, int wakeFd,
                                                        IoResult& result) {
    ClientError error;
    std::optional<Response> response = receive(error, timeoutMs, wakeFd, &result);
    if (!response) {
        return error;
    }
    return std::move(*response);
}

std::optional<Response> Connection::receive(ClientError& error, int timeoutMs, int wakeFd,
                                            IoResult* io) {
    std::string payload;
    std::uint32_t length = 0;
    const IoResult read =
        readFrame(*stream_, kMaxResponseBytes, wakeFd, payload, length, timeoutMs);
    if (io != nullptr) {
        *io = read;
    }
    if (read == IoResult::TimedOut) {
        error = {kExitProtocol, where_ + ": no frame for " + std::to_string(timeoutMs) + " ms"};
        return std::nullopt;
    }
    if (read == IoResult::Woken) {
        error = {kExitProtocol, where_ + ": stopped while waiting for a frame"};
        return std::nullopt;
    }
    if (read == IoResult::TooLarge) {
        error = {kExitProtocol, where_ + ": response of " + std::to_string(length) +
                                    " bytes is above the cap of " +
                                    std::to_string(kMaxResponseBytes)};
        return std::nullopt;
    }
    if (read == IoResult::Error) {
        error = {kExitProtocol, where_ + ": recv: " + std::strerror(errno)};
        return std::nullopt;
    }
    if (read != IoResult::Ok) {
        error = {kExitProtocol, where_ + ": the server closed the connection"};
        return std::nullopt;
    }
    std::optional<Response> response = decodeResponse(payload);
    if (!response) {
        error = {kExitProtocol, where_ + ": the response does not decode"};
    }
    return response;
}

}  // namespace graphstore::server
