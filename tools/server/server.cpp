#include "server.h"

namespace graphstore::server {

std::variant<std::unique_ptr<Server>, std::string> Server::start(cli::Session&,
                                                                 const ServerOptions&) {
    return std::string("graphstore_server: not implemented");
}

std::uint16_t Server::port() const { return 0; }

void Server::run() {}

void Server::stop() {}

std::uint64_t Server::connectionsServed() const { return 0; }

std::uint64_t Server::requestsServed() const { return 0; }

std::uint64_t Server::busyRefused() const { return 0; }

}  // namespace graphstore::server
