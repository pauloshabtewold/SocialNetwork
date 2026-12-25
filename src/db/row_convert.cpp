#include "db/row_convert.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace graphstore::detail {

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
    const std::vector<std::size_t> friends = user.getFriends();
    row.friends.assign(friends.begin(), friends.end());
    return row;
}

std::unique_ptr<User> toUser(storage::UserRow& row) {
    std::vector<std::size_t> friends(row.friends.begin(), row.friends.end());
    return std::make_unique<User>(static_cast<std::size_t>(row.id), std::move(row.name),
                                  static_cast<std::size_t>(row.birthYear),
                                  static_cast<std::size_t>(row.zip), std::move(friends));
}

}  // namespace graphstore::detail
