#include "db/network_store.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "storage/status.h"
#include "storage/user_store.h"

// Converts between User and storage::UserRow. A non-ok Status becomes -1 and
// one diag line; after the users are added, an id mismatch adds one line and
// each dropped unknown friend id adds one line.

namespace graphstore {

namespace {

// User ids, years, zips and friend ids are std::size_t in the graph and u64
// in the store.
static_assert(sizeof(std::size_t) <= sizeof(std::uint64_t),
              "std::size_t values must fit the store's 64-bit fields");

storage::UserRow toRow(const User& user) {
    storage::UserRow row;
    row.id = user.getId();
    row.name = user.getName();
    row.birthYear = user.getYear();
    row.zip = user.getZip();
    for (std::size_t friendId : user.getFriends()) {
        row.friends.push_back(friendId);
    }
    return row;
}

std::unique_ptr<User> toUser(storage::UserRow& row) {
    std::vector<std::size_t> friends;
    friends.reserve(row.friends.size());
    for (std::uint64_t friendId : row.friends) {
        friends.push_back(static_cast<std::size_t>(friendId));
    }
    return std::make_unique<User>(static_cast<std::size_t>(row.id), std::move(row.name),
                                  static_cast<std::size_t>(row.birthYear),
                                  static_cast<std::size_t>(row.zip), std::move(friends));
}

// post: removes friend ids >= numUsers() from users firstId and later, writes
//       one diag line per removed id and returns how many were removed
std::size_t dropUnknownFriends(Network& network, const char* fname, std::size_t firstId,
                               std::ostream& diag) {
    std::size_t dropped = 0;
    for (std::size_t id = firstId; id < network.numUsers(); ++id) {
        User* user = network.getUser(id);
        for (std::size_t friendId : user->getFriends()) {
            if (friendId >= network.numUsers()) {
                diag << fname << ": unknown friend id " << friendId << " of user " << id << "\n";
                user->deleteFriend(friendId);
                ++dropped;
            }
        }
    }
    return dropped;
}

}  // namespace

int saveUsersToStore(Network& network, const char* fname, std::ostream& diag,
                     std::size_t cacheBytes) {
    std::vector<storage::UserRow> rows;
    rows.reserve(network.numUsers());
    for (std::size_t id = 0; id < network.numUsers(); ++id) {
        rows.push_back(toRow(*network.getUser(id)));
    }
    const storage::Status status = storage::saveUsers(fname, rows, cacheBytes);
    if (!status.ok()) {
        diag << status.message() << "\n";
        return -1;
    }
    return 0;
}

int loadUsersFromStore(Network& network, const char* fname, std::ostream& diag,
                       std::size_t cacheBytes) {
    storage::Result<std::vector<storage::UserRow>> loaded = storage::loadUsers(fname, cacheBytes);
    if (!loaded.ok()) {
        diag << loaded.status().message() << "\n";
        return -1;
    }
    const std::size_t firstId = network.numUsers();
    int result = 0;
    for (storage::UserRow& row : loaded.value()) {
        const std::size_t position = network.numUsers();
        const std::uint64_t id = row.id;
        if (network.addUser(toUser(row)) != 0) {
            diag << fname << ": user id " << id << " does not match position " << position
                 << "\n";
            result = -1;
            break;
        }
    }
    // Checked after every user is added, because a friend may be a user that
    // comes later in the store.
    if (dropUnknownFriends(network, fname, firstId, diag) > 0) {
        result = -1;
    }
    return result;
}

}  // namespace graphstore
