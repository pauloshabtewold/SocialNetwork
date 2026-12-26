#ifndef GRAPHSTORE_DB_DURABLE_NETWORK_H
#define GRAPHSTORE_DB_DURABLE_NETWORK_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "graph/network.h"
#include "storage/durable_store.h"
#include "storage/recovery.h"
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
// Not copyable or movable; held by std::unique_ptr.
class DurableNetwork {
    struct OpenKey {
        explicit OpenKey() = default;
    };

public:
    // post: the network rebuilt from the store at path after recovery; every
    //       DurableStore::open error
    static storage::Result<std::unique_ptr<DurableNetwork>> open(
        const std::string& path, storage::DurableOptions options = {});

    DurableNetwork(OpenKey, std::unique_ptr<storage::DurableStore> store, Network network);
    DurableNetwork(const DurableNetwork&) = delete;
    DurableNetwork& operator=(const DurableNetwork&) = delete;
    DurableNetwork(DurableNetwork&&) = delete;
    DurableNetwork& operator=(DurableNetwork&&) = delete;
    ~DurableNetwork() = default;

    // For reads and queries only: a change made directly on this Network is
    // not written to the store and is lost on reopen.
    Network& network();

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

    // post: what DurableStore::findUser, friendsOf, isFriend and verifyIndex
    //       return for the same store
    storage::Result<std::optional<storage::UserRow>> findUser(
        std::size_t id, storage::LookupPath path = storage::LookupPath::Index);
    storage::Result<std::vector<std::uint64_t>> friendsOf(
        std::size_t id, storage::LookupPath path = storage::LookupPath::Index);
    storage::Result<bool> isFriend(std::size_t a, std::size_t b,
                                   storage::LookupPath path = storage::LookupPath::Index);
    storage::Status verifyIndex();

    std::size_t numUsers();
    std::vector<std::size_t> shortestPath(std::size_t from, std::size_t to);
    std::vector<std::size_t> distanceUser(std::size_t from, std::size_t& to, std::size_t distance);
    std::vector<std::size_t> suggestFriends(std::size_t who, std::size_t& score);
    std::vector<std::vector<std::size_t>> groups();

private:
    std::unique_ptr<storage::DurableStore> store_;
    Network network_;
};

}  // namespace graphstore

#endif
