#include "replication.h"

#include <utility>

namespace graphstore::server {

Follower::Follower(Server& server, std::string store, std::string host, std::uint16_t port)
    : server_(server), store_(std::move(store)), host_(std::move(host)), port_(port) {}

void Follower::start() {
    (void)server_;
    (void)store_;
    (void)host_;
    (void)port_;
}

void Follower::stop() {}

FollowerStatus Follower::status() const {
    return {};
}

}  // namespace graphstore::server
