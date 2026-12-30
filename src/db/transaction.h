#ifndef GRAPHSTORE_DB_TRANSACTION_H
#define GRAPHSTORE_DB_TRANSACTION_H

#include <cstddef>
#include <string>

#include "storage/status.h"

namespace graphstore {

class DurableNetwork;

// A group of changes to a DurableNetwork that commits all at once or not at
// all. Move-only; made by DurableNetwork::begin().
class Transaction {
public:
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    Transaction(Transaction&& other) noexcept = default;
    Transaction& operator=(Transaction&& other) noexcept = default;
    // post: an open transaction is rolled back
    ~Transaction() = default;

    // post: the pending id of the queued user
    storage::Result<std::size_t> addUser(std::string name, std::size_t birthYear, std::size_t zip);
    storage::Status addFriendship(std::size_t a, std::size_t b);
    storage::Status removeFriendship(std::size_t a, std::size_t b);
    std::size_t changeCount() const;
    // post: the number of changes committed; Conflict when another change
    //       committed after begin
    storage::Result<std::size_t> commit();
    storage::Status rollback();

private:
    friend class DurableNetwork;
    explicit Transaction(DurableNetwork& network);

    DurableNetwork* network_ = nullptr;
};

}  // namespace graphstore

#endif
