#include "client.h"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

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

}  // namespace

std::variant<Connection, ClientError> Connection::open(const std::string& host,
                                                      std::uint16_t port) {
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
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        return ClientError{kExitProtocol, where + ": connect: " + std::strerror(errno)};
    }
    if (!configureSocket(fd)) {
        return ClientError{kExitProtocol,
                           where + ": cannot configure the socket: " + std::strerror(errno)};
    }
    if (sendAll(fd, std::string(kMagic.begin(), kMagic.end())) != IoResult::Ok) {
        return ClientError{kExitProtocol, where + ": send: " + std::strerror(errno)};
    }
    ClientError error;
    const std::optional<Response> greeting = connection.receive(error);
    if (!greeting) {
        return error;
    }
    if (greeting->code == kExitBusy) {
        return ClientError{kExitBusy, oneLine(greeting->err)};
    }
    if (greeting->code == kExitProtocol) {
        return ClientError{kExitProtocol, where + ": " + oneLine(greeting->err)};
    }
    if (greeting->code != 0) {
        return ClientError{kExitProtocol,
                           where + ": bad greeting with code " + std::to_string(greeting->code)};
    }
    return connection;
}

Connection::Connection(int fd, std::string where) : fd_(fd), where_(std::move(where)) {}

Connection::Connection(Connection&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)), where_(std::move(other.where_)) {}

Connection& Connection::operator=(Connection&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = std::exchange(other.fd_, -1);
        where_ = std::move(other.where_);
    }
    return *this;
}

Connection::~Connection() {
    if (fd_ >= 0) {
        ::close(fd_);
    }
}

std::variant<Response, ClientError> Connection::call(const std::string& line) {
    if (sendAll(fd_, encodeRequest(line)) != IoResult::Ok) {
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
    if (sendAll(fd_, encodeRequest(line)) != IoResult::Ok) {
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
    const IoResult read = readFrame(fd_, kMaxResponseBytes, wakeFd, payload, length, timeoutMs);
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
