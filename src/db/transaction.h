#ifndef GRAPHSTORE_DB_TRANSACTION_H
#define GRAPHSTORE_DB_TRANSACTION_H

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/status.h"

namespace graphstore {

class DurableNetwork;

// Several changes to a DurableNetwork that commit together or not at all.
// From DurableNetwork::begin. Changes are buffered here and hold no latch
// until commit, so an open transaction never blocks another reader or writer;
// reads made while it is open see the committed state only, not its own
// queued changes. commit writes every change in one log group and is refused
// with Conflict, writing nothing, when any change committed after begin, so
// committed transactions are serializable (first committer wins).
//
// Each queued change is checked as the direct DurableNetwork call would check
// it, with the same message, against the committed state plus the changes
// queued before it. After commit or rollback the transaction is closed and
// every call returns InvalidArgument "the transaction is closed". A
// transaction destroyed while open is rolled back.
//
// Move-only. Not thread-safe: one transaction is used by one thread at a
// time; the network it came from must outlive it.
class Transaction {
public:
    Transaction(Transaction&& other) noexcept;
    Transaction& operator=(Transaction&& other) noexcept;
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    ~Transaction() = default;

    // post: the id the user gets if the transaction commits: the users at
    //       begin plus the users queued before it
    storage::Result<std::size_t> addUser(std::string name, std::size_t birthYear, std::size_t zip);

    // post: Ok once the friendship is queued
    storage::Status addFriendship(std::size_t a, std::size_t b);

    // post: Ok once the removal is queued
    storage::Status removeFriendship(std::size_t a, std::size_t b);

    // post: the changes queued so far
    std::size_t changeCount() const;
    // post: the users at begin plus the users queued, so ids below it name a
    //       committed or a queued user
    std::size_t userCount() const;
    bool isOpen() const;

    // post: the number of changes, once all of them are durable and in the
    //       Network; Conflict "<path>: another change committed after begin"
    //       with nothing written when the network's write version moved since
    //       begin; any DurableStore::applyBatch error. An IoError can still
    //       mean committed: once the closing record of the group is written,
    //       a reopen of the store may find every change applied, so read
    //       before retrying. The transaction is closed afterwards either way
    storage::Result<std::size_t> commit();

    // post: the queued changes dropped (changeCount() before the call says
    //       how many); the transaction is closed
    storage::Status rollback();

private:
    friend class DurableNetwork;

    Transaction(DurableNetwork& network, std::uint64_t version, std::size_t users);

    storage::Status closedStatus() const;
    // post: InvalidArgument "<path>: unknown user <id>" for an id that is not
    //       a committed or a queued user
    storage::Status checkUser(std::size_t id) const;
    // post: whether a lists b, as stored or as the queued changes leave it; a
    //       queued change sets both directions
    bool friends(std::size_t a, std::size_t b) const;

    DurableNetwork* network_;
    std::uint64_t version_;
    std::size_t usersAtBegin_;
    std::size_t queuedUsers_ = 0;
    std::vector<storage::BatchOp> ops_;
    // Queued friendship changes as ordered pairs, smaller id first.
    std::set<std::pair<std::size_t, std::size_t>> added_;
    std::set<std::pair<std::size_t, std::size_t>> removed_;
    bool open_ = true;
};

}  // namespace graphstore

#endif
