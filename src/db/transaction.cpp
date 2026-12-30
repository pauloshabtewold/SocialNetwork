#include "db/transaction.h"

#include <mutex>
#include <string>
#include <utility>

#include "db/durable_network.h"

// The buffered side of a transaction and its commit; the contract is in
// transaction.h.

namespace graphstore {

namespace {

std::pair<std::size_t, std::size_t> ordered(std::size_t a, std::size_t b) {
    return a < b ? std::pair{a, b} : std::pair{b, a};
}

}  // namespace

Transaction::Transaction(DurableNetwork& network, std::uint64_t version, std::size_t users)
    : network_(&network), version_(version), usersAtBegin_(users) {}

Transaction::Transaction(Transaction&& other) noexcept
    : network_(other.network_),
      version_(other.version_),
      usersAtBegin_(other.usersAtBegin_),
      queuedUsers_(other.queuedUsers_),
      ops_(std::move(other.ops_)),
      added_(std::move(other.added_)),
      removed_(std::move(other.removed_)),
      open_(std::exchange(other.open_, false)) {}

Transaction& Transaction::operator=(Transaction&& other) noexcept {
    if (this != &other) {
        network_ = other.network_;
        version_ = other.version_;
        usersAtBegin_ = other.usersAtBegin_;
        queuedUsers_ = other.queuedUsers_;
        ops_ = std::move(other.ops_);
        added_ = std::move(other.added_);
        removed_ = std::move(other.removed_);
        open_ = std::exchange(other.open_, false);
    }
    return *this;
}

storage::Status Transaction::closedStatus() const {
    return storage::Status(storage::StatusCode::InvalidArgument, "the transaction is closed");
}

storage::Status Transaction::checkUser(std::size_t id) const {
    if (id >= userCount()) {
        return storage::Status(storage::StatusCode::InvalidArgument,
                               network_->store_->path() + ": unknown user " + std::to_string(id));
    }
    return storage::Status::okStatus();
}

bool Transaction::friends(std::size_t a, std::size_t b) const {
    const auto pair = ordered(a, b);
    if (added_.contains(pair)) {
        return true;
    }
    if (removed_.contains(pair) || a >= usersAtBegin_ || b >= usersAtBegin_) {
        return false;
    }
    return network_->committedFriends(a, b);
}

storage::Result<std::size_t> Transaction::addUser(std::string name, std::size_t birthYear,
                                                  std::size_t zip) {
    if (!open_) {
        return closedStatus();
    }
    const std::size_t id = usersAtBegin_ + queuedUsers_;
    storage::BatchOp op;
    op.kind = storage::BatchOp::Kind::AddUser;
    op.row = {id, std::move(name), birthYear, zip, {}};
    // The record size check the store makes at commit, made now so a name
    // too long for a page is refused when it is queued.
    const storage::Status sizes = storage::checkRecordSizes(network_->store_->path(), {op.row});
    if (!sizes.ok()) {
        return sizes;
    }
    ops_.push_back(std::move(op));
    ++queuedUsers_;
    return id;
}

storage::Status Transaction::addFriendship(std::size_t a, std::size_t b) {
    if (!open_) {
        return closedStatus();
    }
    storage::Status status = checkUser(a);
    if (status.ok()) {
        status = checkUser(b);
    }
    const std::string& path = network_->store_->path();
    if (status.ok() && a == b) {
        status = storage::Status(storage::StatusCode::InvalidArgument,
                                 path + ": user " + std::to_string(a) + " cannot befriend itself");
    }
    if (status.ok()) {
        const std::string refusal = storage::friendshipRefusal(
            storage::BatchOp::Kind::AddFriendship, a, b, friends(a, b), friends(b, a));
        if (!refusal.empty()) {
            status = storage::Status(storage::StatusCode::InvalidArgument, path + ": " + refusal);
        }
    }
    if (!status.ok()) {
        return status;
    }
    removed_.erase(ordered(a, b));
    added_.insert(ordered(a, b));
    ops_.push_back({storage::BatchOp::Kind::AddFriendship, {}, a, b});
    return storage::Status::okStatus();
}

storage::Status Transaction::removeFriendship(std::size_t a, std::size_t b) {
    if (!open_) {
        return closedStatus();
    }
    storage::Status status = checkUser(a);
    if (status.ok()) {
        status = checkUser(b);
    }
    if (status.ok()) {
        const std::string refusal = storage::friendshipRefusal(
            storage::BatchOp::Kind::RemoveFriendship, a, b, friends(a, b), friends(b, a));
        if (!refusal.empty()) {
            status = storage::Status(storage::StatusCode::InvalidArgument,
                                     network_->store_->path() + ": " + refusal);
        }
    }
    if (!status.ok()) {
        return status;
    }
    added_.erase(ordered(a, b));
    removed_.insert(ordered(a, b));
    ops_.push_back({storage::BatchOp::Kind::RemoveFriendship, {}, a, b});
    return storage::Status::okStatus();
}

std::size_t Transaction::changeCount() const {
    return ops_.size();
}

std::size_t Transaction::userCount() const {
    return usersAtBegin_ + queuedUsers_;
}

bool Transaction::isOpen() const {
    return open_;
}

storage::Result<std::size_t> Transaction::commit() {
    if (!open_) {
        return closedStatus();
    }
    open_ = false;
    const std::vector<storage::BatchOp> ops = std::move(ops_);
    ops_.clear();
    const std::unique_lock<storage::SharedLatch> lock(network_->latch_);
    const storage::Status refused = network_->refuseBroken();
    if (!refused.ok()) {
        return refused;
    }
    if (network_->version_ != version_) {
        return storage::Status(storage::StatusCode::Conflict,
                               network_->store_->path() +
                                   ": another change committed after begin");
    }
    const storage::Status applied = network_->store_->applyBatch(ops);
    if (!applied.ok()) {
        return applied;
    }
    network_->applyToNetwork(ops);
    if (!ops.empty()) {
        ++network_->version_;
    }
    return ops.size();
}

storage::Status Transaction::rollback() {
    if (!open_) {
        return closedStatus();
    }
    open_ = false;
    ops_.clear();
    added_.clear();
    removed_.clear();
    return storage::Status::okStatus();
}

}  // namespace graphstore
