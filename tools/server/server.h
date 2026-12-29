#ifndef GRAPHSTORE_TOOLS_SERVER_SERVER_H
#define GRAPHSTORE_TOOLS_SERVER_SERVER_H

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "commands.h"

namespace graphstore::server {

using Runner = int (*)(cli::Session&, const std::vector<std::string>&, std::ostream&,
                       std::ostream&);

struct ServerOptions {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    std::size_t maxConnections = 64;
    Runner runner = cli::runCommand;
};

class Server {
public:
    static std::variant<std::unique_ptr<Server>, std::string> start(cli::Session& session,
                                                                     const ServerOptions& options);

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    Server(Server&&) = delete;
    Server& operator=(Server&&) = delete;
    ~Server() = default;

    std::uint16_t port() const;
    void run();
    void stop();
    std::uint64_t connectionsServed() const;
    std::uint64_t requestsServed() const;
    std::uint64_t busyRefused() const;

private:
    Server() = default;
};

}  // namespace graphstore::server

#endif
