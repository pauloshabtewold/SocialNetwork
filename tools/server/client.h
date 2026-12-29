#ifndef GRAPHSTORE_TOOLS_SERVER_CLIENT_H
#define GRAPHSTORE_TOOLS_SERVER_CLIENT_H

// The client side of GSP1 (protocol.h), shared by graphstore_client and
// graphstore_loadgen.

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

#include "protocol.h"

namespace graphstore::server {

// code is kExitBusy for a server at its connection cap, else kExitProtocol;
// message is one line, without a line end, naming the server as
// '<host>:<port>' unless it is the server's own busy line.
struct ClientError {
    int code = kExitProtocol;
    std::string message;
};

// One connection that has passed the greeting. Movable, not copyable; closes
// its socket when destroyed.
class Connection {
public:
    // post: a connection to host (an IPv4 literal; names are not resolved)
    //       and port that sent kMagic and read a code 0 greeting; the error
    //       on a connect failure, a busy or error frame, a bad greeting or end
    //       of stream
    static std::variant<Connection, ClientError> open(const std::string& host,
                                                      std::uint16_t port);

    Connection(Connection&& other) noexcept;
    Connection& operator=(Connection&& other) noexcept;
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    ~Connection();

    // post: the server's response to line; the error when the send fails,
    //       the server closes mid-frame, or the response is above
    //       kMaxResponseBytes or does not decode
    std::variant<Response, ClientError> call(const std::string& line);

private:
    Connection(int fd, std::string where);
    // post: the next response frame on fd_, decoded; nothing with error set
    //       otherwise
    std::optional<Response> receive(ClientError& error);

    int fd_ = -1;
    // '<host>:<port>', the name every error message gives the server.
    std::string where_;
};

}  // namespace graphstore::server

#endif
