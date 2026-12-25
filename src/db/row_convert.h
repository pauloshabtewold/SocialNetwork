#ifndef GRAPHSTORE_DB_ROW_CONVERT_H
#define GRAPHSTORE_DB_ROW_CONVERT_H

#include <memory>

#include "graph/network.h"
#include "storage/user_store.h"

// Conversions between the graph's User and the store's UserRow, shared by the
// snapshot adapter (network_store.cpp) and DurableNetwork.

namespace graphstore::detail {

// post: the row holding user's id, name, birth year, zip and friend ids
storage::UserRow toRow(const User& user);

// post: a User built from row; row's name and friend list are moved out
std::unique_ptr<User> toUser(storage::UserRow& row);

}  // namespace graphstore::detail

#endif
