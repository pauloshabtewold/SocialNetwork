#ifndef GRAPHSTORE_TOOLS_SERVER_REPLICATION_H
#define GRAPHSTORE_TOOLS_SERVER_REPLICATION_H

// Leader-follower replication by WAL shipping: the follower side of a
// graphstore_server started with --follow-host and --follow-port.

#include <cstdint>
#include <string>

namespace graphstore::server {

class Server;

// A leader drops a follower stream whose socket takes no bytes for this long.
inline constexpr int kReplSendTimeoutMs = 30000;

struct FollowerStatus {
    std::string leader;
    std::uint64_t appliedLsn = 0;
    bool connected = false;
    std::uint64_t snapshots = 0;
};

// One thread that subscribes to the leader at host:port and applies what it
// ships to the store of server.
class Follower {
public:
    Follower(Server& server, std::string store, std::string host, std::uint16_t port);

    void start();
    void stop();
    FollowerStatus status() const;

private:
    Server& server_;
    std::string store_;
    std::string host_;
    std::uint16_t port_;
};

}  // namespace graphstore::server

#endif
