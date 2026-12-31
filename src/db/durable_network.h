#ifndef GRAPHSTORE_DB_DURABLE_NETWORK_H
#define GRAPHSTORE_DB_DURABLE_NETWORK_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "db/transaction.h"
#include "graph/network.h"
#include "storage/durable_store.h"
#include "storage/recovery.h"
#include "storage/shared_latch.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace graphstore {

// A Network whose users and friendships are kept in a DurableStore. Each
// mutation goes to the store first and is applied to the in-memory Network
// only after the store returned Ok, so Ok means the change survives a crash
// and an error leaves the Network unchanged. Methods take user ids, not
// names: Network::addConnection matches names by last hit. Posts are not
// stored. The lookups read the store's pages (its index or its record pages),
// not the in-memory Network.
//
// Threads: addUser, addFriendship, removeFriendship, replaceWith, checkpoint
// and close hold this object's latch alone across the store call and the
// Network update, so two threads never get the same new id and a query never
// sees the Network half updated. numUsers, shortestPath, distanceUser,
// suggestFriends and groups hold it shared and run in parallel, because those
// Network methods write only locals. findUser, friendsOf, isFriend,
// verifyIndex and recovery go straight to the store, which has its own latch.
// The queries are wrappers, not a Network& handed out under a shared latch,
// because a caller could mutate that Network while other readers run.
// Lock order: this latch, then the store's.
//
// begin starts a Transaction that buffers changes and holds no latch until
// its commit; commit holds this latch alone. Every committed change bumps a
// write version, and a commit whose begin saw an older version is refused
// with Conflict, so committed transactions are serializable: each acts as if
// it ran alone at its commit (first committer wins).
//
// Not copyable or movable; held by std::unique_ptr.
class DurableNetwork {
    struct OpenKey {
        explicit OpenKey() = default;
    };

public:
    // post: the network rebuilt from the store at path after recovery; every
    //       DurableStore::open error. options.createIfMissing passes through
    //       to DurableStore::open, so with false a path with no store is
    //       NotFound and nothing is created there
    static storage::Result<std::unique_ptr<DurableNetwork>> open(
        const std::string& path, storage::DurableOptions options = {});

    DurableNetwork(OpenKey, std::unique_ptr<storage::DurableStore> store, Network network);
    DurableNetwork(const DurableNetwork&) = delete;
    DurableNetwork& operator=(const DurableNetwork&) = delete;
    DurableNetwork(DurableNetwork&&) = delete;
    DurableNetwork& operator=(DurableNetwork&&) = delete;
    ~DurableNetwork() = default;

    // For reads and queries only: a change made directly on this Network is
    // not written to the store and is lost on reopen. For single-threaded use:
    // not safe while another thread uses this DurableNetwork; the queries
    // below are the thread-safe way to read the graph.
    Network& network();

    // Thread-safe queries: each answers what the Network method of the same
    // name answers for network(). Non-const like those methods, which
    // src/graph declares non-const.
    std::size_t numUsers();
    // post: what Network::shortestPath(from, to) returns
    std::vector<std::size_t> shortestPath(std::size_t from, std::size_t to);
    // post: what Network::distanceUser(from, to, distance) returns and sets
    std::vector<std::size_t> distanceUser(std::size_t from, std::size_t& to, std::size_t distance);
    // post: what Network::suggestFriends(who, score) returns and sets
    std::vector<std::size_t> suggestFriends(std::size_t who, std::size_t& score);
    // post: what Network::groups() returns
    std::vector<std::vector<std::size_t>> groups();

    // post: the id of the new user once it is durable
    storage::Result<std::size_t> addUser(std::string name, std::size_t birthYear, std::size_t zip);

    // post: Ok once the friendship is durable and on both users' lists
    storage::Status addFriendship(std::size_t a, std::size_t b);

    // post: Ok once the removal is durable and off both users' lists
    storage::Status removeFriendship(std::size_t a, std::size_t b);

    // post: Ok once the store holds exactly source's users and friendships;
    //       the Network is then source
    storage::Status replaceWith(Network source);

    storage::Status checkpoint();

    // post: checkpoints and releases the store; later writes are refused
    storage::Status close();

    // post: what the replay at open did
    const storage::RecoveryReport& recovery() const;

    // post: an open transaction over this network that has seen the current
    //       write version; it must not outlive this object
    Transaction begin();

    // Replication: a leader reads its log groups and data file with these,
    // which take only the store's latch shared; a follower applies what it
    // received with applyShipped and installSnapshot, which hold this latch
    // alone, rebuild the Network from the store's rows and bump the write
    // version, so an open transaction on a follower can never commit over
    // shipped changes.
    // post: what DurableStore::shipRecords, snapshotData and nextLsn return
    storage::Result<storage::Shippable> shipRecords(storage::Lsn from, std::size_t maxBytes);
    storage::Result<storage::DurableStore::DataSnapshot> snapshotData();
    storage::Lsn nextLsn() const;
    // post: what DurableStore::applyShipped and installSnapshot return, the
    //       Network rebuilt from the store's rows on Ok. When the store
    //       failed after it began to change, so it refuses writes, or its
    //       rows rebuild no Network: Corruption, the Network emptied, and
    //       every later change, apply and commit on this object refused with
    //       that Corruption until the store is reopened
    storage::Status applyShipped(std::string_view bytes);
    storage::Status installSnapshot(const std::string& snapshotPath, storage::Lsn nextLsn);
    // post: Ok while the graph matches the store; the Corruption a failed
    //       apply or install left otherwise, the one every change gets.
    //       Takes the latch shared. The queries above still answer from the
    //       emptied graph, so a server checks this before it answers
    storage::Status brokenStatus() const;

    // post: what DurableStore::findUser, friendsOf, isFriend and verifyIndex
    //       return for the same store
    storage::Result<std::optional<storage::UserRow>> findUser(
        std::size_t id, storage::LookupPath path = storage::LookupPath::Index);
    storage::Result<std::vector<std::uint64_t>> friendsOf(
        std::size_t id, storage::LookupPath path = storage::LookupPath::Index);
    storage::Result<bool> isFriend(std::size_t a, std::size_t b,
                                   storage::LookupPath path = storage::LookupPath::Index);
    storage::Status verifyIndex();

private:
    friend class Transaction;

    // pre: latch_ held alone; ops already passed the store's validation
    // post: each op applied to the Network in order
    void applyToNetwork(const std::vector<storage::BatchOp>& ops);
    // post: whether user a of the committed Network lists b; takes latch_
    //       shared
    bool committedFriends(std::size_t a, std::size_t b);
    // post: the Network of rows, the users in file order; Corruption naming
    //       path when a row's id is not its position
    static storage::Result<Network> networkOf(const std::string& path,
                                              std::vector<storage::UserRow>& rows);
    // pre: latch_ held
    // post: Ok, or the Corruption a failed publishRows left
    storage::Status refuseBroken() const;
    // pre: latch_ held alone; stored is what the store apply or install
    //      returned, rows the rows it gave
    // post: on Ok network_ rebuilt from rows, version_ bumped and stored
    //       returned; markBroken's Corruption when the store now refuses
    //       writes or rows rebuild no Network; stored otherwise
    storage::Status publishRows(const storage::Status& stored,
                                std::vector<storage::UserRow>& rows);
    // pre: latch_ held alone
    // post: network_ emptied, version_ bumped, broken_ set naming cause and
    //       its Corruption returned
    storage::Status markBroken(const storage::Status& cause);

    std::unique_ptr<storage::DurableStore> store_;
    Network network_;
    // Bumped under latch_ held alone by every change that commits: addUser,
    // addFriendship, removeFriendship, replaceWith, a Transaction commit,
    // applyShipped and installSnapshot.
    std::uint64_t version_ = 0;
    // Set under latch_ held alone by markBroken; read under latch_.
    std::optional<std::string> broken_;
    mutable storage::SharedLatch latch_;
};

}  // namespace graphstore

#endif
