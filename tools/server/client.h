#ifndef GRAPHSTORE_TOOLS_SERVER_CLIENT_H
#define GRAPHSTORE_TOOLS_SERVER_CLIENT_H

#include <cstdint>
#include <string>
#include <variant>

#include "protocol.h"

namespace graphstore::server {

struct ClientError {
    int code = 0;
    std::string message;
};

class Connection {
public:
    static std::variant<Connection, ClientError> open(const std::string& host, std::uint16_t port);

    Connection(Connection&& other) noexcept;
    Connection& operator=(Connection&& other) noexcept;
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    ~Connection();

    std::variant<Response, ClientError> call(const std::string& line);

private:
    Connection() = default;
    int fd_ = -1;
};

}  // namespace graphstore::server

#endif
