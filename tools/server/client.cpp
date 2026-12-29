#include "client.h"

namespace graphstore::server {

std::variant<Connection, ClientError> Connection::open(const std::string&, std::uint16_t) {
    return ClientError{kExitProtocol, "not implemented"};
}

Connection::Connection(Connection&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }

Connection& Connection::operator=(Connection&& other) noexcept {
    fd_ = other.fd_;
    other.fd_ = -1;
    return *this;
}

Connection::~Connection() = default;

std::variant<Response, ClientError> Connection::call(const std::string&) {
    return ClientError{kExitProtocol, "not implemented"};
}

}  // namespace graphstore::server
