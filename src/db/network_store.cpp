#include "db/network_store.h"

#include <cstdint>
#include <string>
#include <vector>

#include "db/row_convert.h"
#include "storage/status.h"
#include "storage/user_store.h"

// Saves and loads a Network through storage::UserRow (row_convert.h). A non-ok
// Status becomes -1 and one diag line; after the users are added, an id
// mismatch adds one line and each dropped unknown friend id adds one line.

namespace graphstore {

namespace {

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
        rows.push_back(detail::toRow(*network.getUser(id)));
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
        if (network.addUser(detail::toUser(row)) != 0) {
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
