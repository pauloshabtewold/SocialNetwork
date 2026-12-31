#ifndef GRAPHSTORE_TOOLS_SERVER_REPLICATION_H
#define GRAPHSTORE_TOOLS_SERVER_REPLICATION_H

// Leader-follower replication over GSP1. A follower connects to a leader
// started with --leader and sends one request, 'repl-follow <epoch|->
// <next-lsn>'. The leader answers with a stream of code 0 response frames
// whose stdout is one binary message each (integers big-endian, like the GSP1
// lengths):
//   Records        u8 1, u32 count, then count raw log records, whole closed
//                  groups exactly as the leader logged them, CRC32 included
//   SnapshotBegin  u8 2, u64 next LSN, u64 total bytes, u64 epoch
//   SnapshotChunk  u8 3, then up to kReplChunkBytes bytes of the data file
//   SnapshotEnd    u8 4, u32 CRC32 of the whole snapshot
//   Heartbeat      u8 5, u64 the leader's next LSN, u64 epoch
// The leader sends a snapshot first when the follower names no epoch, another
// epoch, or an LSN that precedes its log's start. The epoch is a random number drawn
// once per leader run: within one run the store's flock keeps the leader's
// history linear, so an equal epoch proves the follower holds a prefix of it.
//
// Not covered: more than one leader, failover, followers of followers.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "client.h"
#include "commands.h"
#include "stream.h"
#include "tls_stream.h"

namespace graphstore::server {

class Server;

// Design defaults, not measured optima.
// A snapshot is sent in chunks of this size, so one frame stays small.
inline constexpr std::size_t kReplChunkBytes = 1 << 20;
// A transaction pins at most 62 data and 62 index pages, 124 images of 4096
// bytes plus record headers, so a 4 MiB batch always holds several whole
// groups; it stays far below kMaxResponseBytes and bounds follower memory per
// batch, while larger batches mean fewer follower reopen passes.
inline constexpr std::size_t kReplBatchBytes = 4 << 20;
// The leader sleeps this long on its wake pipe between log checks.
inline constexpr int kReplPollMs = 50;
// An idle leader sends a heartbeat this often, so a follower can tell an
// idle live leader from a dead one.
inline constexpr int kReplHeartbeatMs = 1000;
// A follower reconnects after this much silence: five missed heartbeats, so
// one late heartbeat under load never forces a reconnect and a snapshot.
inline constexpr int kReplReadTimeoutMs = 5000;
// The first wait between subscriptions; it doubles after each one that made
// no progress, up to kReplMaxReconnectMs.
inline constexpr int kReplReconnectMs = 1000;
// A fault that lasts costs the leader at most one subscription, and possibly
// one snapshot, a minute.
inline constexpr int kReplMaxReconnectMs = 60000;
// A follower that stops reading without closing is dropped after this long
// with no byte sent, which frees its connection slot.
inline constexpr int kReplSendTimeoutMs = 30000;
static_assert(kReplReadTimeoutMs >= 4 * kReplHeartbeatMs,
              "a follower must outwait several heartbeats before it reconnects");

enum class ReplKind : std::uint8_t {
    Records = 1,
    SnapshotBegin = 2,
    SnapshotChunk = 3,
    SnapshotEnd = 4,
    Heartbeat = 5,
};

// One decoded message; the fields its kind does not carry stay zero or empty.
struct ReplMessage {
    ReplKind kind = ReplKind::Heartbeat;
    std::uint32_t count = 0;
    std::string bytes;
    std::uint64_t nextLsn = 0;
    std::uint64_t totalBytes = 0;
    std::uint64_t epoch = 0;
    std::uint32_t crc32 = 0;
};

std::string encodeRecords(std::uint32_t count, std::string_view rawRecords);
std::string encodeSnapshotBegin(std::uint64_t nextLsn, std::uint64_t totalBytes,
                                std::uint64_t epoch);
std::string encodeSnapshotChunk(std::string_view bytes);
std::string encodeSnapshotEnd(std::uint32_t crc32);
std::string encodeHeartbeat(std::uint64_t leaderNextLsn, std::uint64_t epoch);

// post: the message out holds; nothing for an empty out, an unknown kind or
//       a fixed-size message of the wrong length. Records and SnapshotChunk
//       take the rest of out as bytes; the record CRC32s are checked when the
//       follower appends them
std::optional<ReplMessage> decodeReplMessage(std::string_view out);

// post: epoch as 16 lower-case hex digits, the form repl-follow and the role
//       line use
std::string epochText(std::uint64_t epoch);

// pre: request is the 'repl-follow ...' line the connection on stream sent
// post: the follower on stream streamed until it goes away, a send makes no
//       progress for sendTimeoutMs, wakeFd is readable or the store fails.
//       Every send polls wakeFd, so stop() ends the stream at once. A stream
//       that has nothing to ship sends a heartbeat at once and then every
//       kReplHeartbeatMs. A snapshot is built and sent only while the stream
//       holds snapshotSlot, so a leader holds at most one snapshot copy in
//       memory however many followers need one. The holder keeps it for
//       its whole transfer, however slowly the follower reads; a stream that
//       finds the slot taken waits, in no set order, checking wakeFd and the
//       follower socket every kReplPollMs
void streamToFollower(Stream& stream, cli::Session& session, std::uint64_t epoch,
                      std::string_view request, int wakeFd, int sendTimeoutMs,
                      std::mutex& snapshotSlot);

// How a follower reaches its leader: the leader's token, sent in the auth
// line after the greeting, and the CA its TLS certificate must chain to.
struct FollowerOptions {
    std::string token;
    TlsConfig tls;
};

struct FollowerStatus {
    // '<host>:<port>' of the leader.
    std::string leader;
    // The LSN of the last record this store holds: its next LSN minus 1.
    std::uint64_t appliedLsn = 0;
    // Set once the leader's first heartbeat or record batch on the current
    // subscription was received and applied, or its snapshot installed;
    // cleared when the subscription ends. Frames of a snapshot still in
    // transfer do not set it, so connected with appliedLsn equal to the
    // leader's next LSN minus 1 means caught up with that leader run.
    bool connected = false;
    // The leader epoch the current subscription confirmed: the heartbeat's,
    // the installed snapshot's, or for a record batch the epoch this
    // follower subscribed with; 0 while not connected.
    std::uint64_t epoch = 0;
    // Snapshots installed since start.
    std::uint64_t snapshots = 0;
    // Set when an apply or install left the store's graph handle broken:
    // the follower then stops subscribing until the server is restarted.
    bool broken = false;
};

// The follower side: one thread that subscribes to the leader, applies each
// Records message and installs each snapshot under the server gate held
// alone, and after a failure or kReplReadTimeoutMs of silence, the connect
// and the greeting included, waits and subscribes again: kReplReconnectMs
// after a subscription that applied a batch, installed a snapshot or took a
// heartbeat, else twice the last wait, at most kReplMaxReconnectMs. A cause
// that repeats is written to stderr once until a subscription makes
// progress. An
// apply or install that leaves the graph handle broken (DurableNetwork's
// "reopen the store" Corruption) ends the thread instead: every later
// subscribe would fail the same way, and each could cost the leader a whole
// snapshot. After a snapshot it writes
// <store>.replica ('epoch=<hex> leader=<host>:<port>') through a temp file
// and a rename; the epoch it holds is sent with the next subscribe.
//
// Not copyable or movable: the thread points at it.
class Follower {
public:
    Follower(Server& server, std::string store, std::string host, std::uint16_t port,
             FollowerOptions options = {});
    Follower(const Follower&) = delete;
    Follower& operator=(const Follower&) = delete;
    Follower(Follower&&) = delete;
    Follower& operator=(Follower&&) = delete;
    // post: stop() called and the thread joined
    ~Follower();

    // post: the follower thread runs; throws std::system_error when its wake
    //       pipe or thread cannot be made
    void start();

    // post: the thread woken, stopped and joined; safe more than once
    void stop();

    // post: a copy of the status, taken under the status mutex
    FollowerStatus status() const;

private:
    struct SnapshotReceipt;

    void run();
    // post: one subscription served until it fails, goes silent or stop()
    void follow();
    // post: a connection to the leader past the greeting and auth line;
    //       nothing after a failure, whose cause reportOpenError was given
    //       unless stop() caused it
    std::optional<Connection> connectToLeader();
    // post: message applied to the store or to the snapshot in receipt, held
    //       set to the epoch an installed snapshot carries; false after the
    //       failure line when the subscription must end
    bool handleMessage(const ReplMessage& message, SnapshotReceipt& receipt,
                       std::uint64_t& held);
    bool applyRecords(std::uint32_t count, const std::string& bytes, std::uint64_t held);
    bool receiveSnapshotChunk(SnapshotReceipt& receipt, const std::string& bytes);
    bool installReceivedSnapshot(SnapshotReceipt& receipt, std::uint32_t crc32,
                                 std::uint64_t& held);
    // post: '<host>:<port>: replication: <why>' on stderr
    void reportFailure(const std::string& why) const;
    // post: reportFailure(why) unless why equals the last cause written since
    //       the last progress
    void reportFailureOnce(const std::string& why);
    // post: this subscription counts as progress: the next wait is
    //       kReplReconnectMs and the next cause is written
    void madeProgress();
    // post: the connection error on stderr unless it equals the last one
    //       written since the last successful connect
    void reportOpenError(const std::string& message);
    // post: the epoch in <store>.replica, nothing without a readable marker
    std::optional<std::uint64_t> markerEpoch() const;
    bool writeMarker(std::uint64_t epoch) const;
    void setConnected(bool connected, std::uint64_t epoch = 0);
    // post: true, status broken set and the cause on stderr, when the
    //       session's graph handle is broken
    bool stopIfBroken();
    void setApplied(bool snapshot);

    Server& server_;
    const std::string store_;
    const std::string host_;
    const std::uint16_t port_;
    const FollowerOptions options_;
    int wakeRead_ = -1;
    int wakeWrite_ = -1;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    // Touched only by the follower thread.
    std::string lastOpenError_;
    std::string lastFailure_;
    bool progressed_ = false;
    mutable std::mutex statusMutex_;
    FollowerStatus status_;
};

}  // namespace graphstore::server

#endif
