#include "db/durable_network.h"

#include <algorithm>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <vector>

#include "db/row_convert.h"
#include "storage/user_store.h"

// Store first, memory after: the order that makes the store's Ok the
// durability point of every change. Each mutation holds latch_ alone for its
// whole body, so reading the next id, the store call and the Network update
// are one critical section.

namespace graphstore {

storage::Result<std::unique_ptr<DurableNetwork>> DurableNetwork::open(
    const std::string& path, storage::DurableOptions options) {
    // openWithRows hands out the rows its own data-page pass decoded, so open
    // reads each page once.
    storage::Result<storage::DurableStore::OpenedStore> opened =
        storage::DurableStore::openWithRows(path, options);
    if (!opened.ok()) {
        return opened.status();
    }
    std::unique_ptr<storage::DurableStore> store = std::move(opened.value().store);
    storage::Result<Network> network = networkOf(path, opened.value().rows);
    if (!network.ok()) {
        return network.status();
    }
    return std::make_unique<DurableNetwork>(OpenKey{}, std::move(store),
                                            std::move(network).value());
}

storage::Result<Network> DurableNetwork::networkOf(const std::string& path,
                                                   std::vector<storage::UserRow>& rows) {
    Network network;
    for (storage::UserRow& row : rows) {
        const std::size_t position = network.numUsers();
        if (network.addUser(detail::toUser(row)) != 0) {
            return storage::Status(storage::StatusCode::Corruption,
                                   path + ": user record " + std::to_string(position) +
                                       " does not hold id " + std::to_string(position));
        }
    }
    return network;
}

storage::Result<storage::Shippable> DurableNetwork::shipRecords(storage::Lsn from,
                                                                std::size_t maxBytes) {
    return store_->shipRecords(from, maxBytes);
}

storage::Result<storage::DurableStore::DataSnapshot> DurableNetwork::snapshotData() {
    return store_->snapshotData();
}

storage::Lsn DurableNetwork::nextLsn() const {
    return store_->nextLsn();
}

storage::Status DurableNetwork::refuseBroken() const {
    if (!broken_) {
        return storage::Status::okStatus();
    }
    return storage::Status(storage::StatusCode::Corruption, *broken_);
}

storage::Status DurableNetwork::brokenStatus() const {
    const std::shared_lock<storage::SharedLatch> lock(latch_);
    return refuseBroken();
}

storage::Status DurableNetwork::markBroken(const storage::Status& cause) {
    // The store may hold rows the graph does not, so the graph is emptied
    // rather than left to answer for a state that differs from the store's.
    network_ = Network();
    ++version_;
    broken_ = store_->path() + ": the graph no longer matches the store after a " +
              "replication apply failed (" + cause.message() + "); reopen the store";
    return refuseBroken();
}

storage::Status DurableNetwork::publishRows(const storage::Status& stored,
                                            std::vector<storage::UserRow>& rows) {
    if (!stored.ok()) {
        // A failure before the store changed anything leaves it taking
        // writes, and the graph still matches it.
        return store_->writeRefusal().ok() ? stored : markBroken(stored);
    }
    storage::Result<Network> network = networkOf(store_->path(), rows);
    if (!network.ok()) {
        return markBroken(network.status());
    }
    network_ = std::move(network).value();
    ++version_;
    return stored;
}

storage::Status DurableNetwork::applyShipped(std::string_view bytes) {
    // Held across the store apply and the graph rebuild, so no query runs
    // between them; on Ok the graph matches the store.
    const std::unique_lock<storage::SharedLatch> lock(latch_);
    const storage::Status refused = refuseBroken();
    if (!refused.ok()) {
        return refused;
    }
    std::vector<storage::UserRow> rows;
    const storage::Status applied = store_->applyShipped(bytes, &rows);
    return publishRows(applied, rows);
}

storage::Status DurableNetwork::installSnapshot(const std::string& snapshotPath,
                                                storage::Lsn nextLsn) {
    // Held across the store install and the graph rebuild, so no query runs
    // between them; on Ok the graph matches the store.
    const std::unique_lock<storage::SharedLatch> lock(latch_);
    const storage::Status refused = refuseBroken();
    if (!refused.ok()) {
        return refused;
    }
    std::vector<storage::UserRow> rows;
    const storage::Status installed = store_->installSnapshot(snapshotPath, nextLsn, &rows);
    return publishRows(installed, rows);
}

DurableNetwork::DurableNetwork(OpenKey, std::unique_ptr<storage::DurableStore> store,
                               Network network)
    : store_(std::move(store)), network_(std::move(network)) {}

Network& DurableNetwork::network() {
    return network_;
}

storage::Result<std::size_t> DurableNetwork::addUser(std::string name, std::size_t birthYear,
                                                     std::size_t zip) {
    const std::unique_lock<storage::SharedLatch> lock(latch_);
    const storage::Status refused = refuseBroken();
    if (!refused.ok()) {
        return refused;
    }
    const std::size_t id = network_.numUsers();
    const storage::Status added = store_->addUser({id, name, birthYear, zip, {}});
    if (!added.ok()) {
        return added;
    }
    network_.addUser(std::make_unique<User>(id, std::move(name), birthYear, zip,
                                            std::vector<std::size_t>{}));
    ++version_;
    return id;
}

storage::Status DurableNetwork::addFriendship(std::size_t a, std::size_t b) {
    const std::unique_lock<storage::SharedLatch> lock(latch_);
    const storage::Status refused = refuseBroken();
    if (!refused.ok()) {
        return refused;
    }
    const storage::Status added = store_->addFriendship(a, b);
    if (added.ok()) {
        network_.getUser(a)->addFriend(b);
        network_.getUser(b)->addFriend(a);
        ++version_;
    }
    return added;
}

storage::Status DurableNetwork::removeFriendship(std::size_t a, std::size_t b) {
    const std::unique_lock<storage::SharedLatch> lock(latch_);
    const storage::Status refused = refuseBroken();
    if (!refused.ok()) {
        return refused;
    }
    const storage::Status removed = store_->removeFriendship(a, b);
    if (removed.ok()) {
        network_.getUser(a)->deleteFriend(b);
        network_.getUser(b)->deleteFriend(a);
        ++version_;
    }
    return removed;
}

storage::Status DurableNetwork::replaceWith(Network source) {
    const std::unique_lock<storage::SharedLatch> lock(latch_);
    const storage::Status refused = refuseBroken();
    if (!refused.ok()) {
        return refused;
    }
    std::vector<storage::UserRow> rows;
    rows.reserve(source.numUsers());
    for (std::size_t id = 0; id < source.numUsers(); ++id) {
        rows.push_back(detail::toRow(*source.getUser(id)));
    }
    const storage::Status replaced = store_->replaceAll(rows);
    if (replaced.ok()) {
        network_ = std::move(source);
        ++version_;
    }
    return replaced;
}

Transaction DurableNetwork::begin() {
    const std::shared_lock<storage::SharedLatch> lock(latch_);
    return Transaction(*this, version_, network_.numUsers());
}

bool DurableNetwork::committedFriends(std::size_t a, std::size_t b) {
    const std::shared_lock<storage::SharedLatch> lock(latch_);
    User* user = network_.getUser(a);
    if (user == nullptr) {
        return false;
    }
    const std::vector<std::size_t> friends = user->getFriends();
    return std::find(friends.begin(), friends.end(), b) != friends.end();
}

void DurableNetwork::applyToNetwork(const std::vector<storage::BatchOp>& ops) {
    for (const storage::BatchOp& op : ops) {
        switch (op.kind) {
            case storage::BatchOp::Kind::AddUser: {
                // toUser moves the name out, so it gets a copy of the op's row.
                storage::UserRow row = op.row;
                network_.addUser(detail::toUser(row));
                break;
            }
            case storage::BatchOp::Kind::AddFriendship:
                network_.getUser(op.a)->addFriend(op.b);
                network_.getUser(op.b)->addFriend(op.a);
                break;
            case storage::BatchOp::Kind::RemoveFriendship:
                network_.getUser(op.a)->deleteFriend(op.b);
                network_.getUser(op.b)->deleteFriend(op.a);
                break;
        }
    }
}

storage::Status DurableNetwork::checkpoint() {
    const std::unique_lock<storage::SharedLatch> lock(latch_);
    return store_->checkpoint();
}

storage::Status DurableNetwork::close() {
    const std::unique_lock<storage::SharedLatch> lock(latch_);
    return store_->close();
}

const storage::RecoveryReport& DurableNetwork::recovery() const {
    return store_->lastRecovery();
}

storage::Result<std::optional<storage::UserRow>> DurableNetwork::findUser(
    std::size_t id, storage::LookupPath path) {
    return store_->findUser(id, path);
}

storage::Result<std::vector<std::uint64_t>> DurableNetwork::friendsOf(std::size_t id,
                                                                      storage::LookupPath path) {
    return store_->friendsOf(id, path);
}

storage::Result<bool> DurableNetwork::isFriend(std::size_t a, std::size_t b,
                                               storage::LookupPath path) {
    return store_->isFriend(a, b, path);
}

storage::Status DurableNetwork::verifyIndex() {
    return store_->verifyIndex();
}

std::size_t DurableNetwork::numUsers() {
    const std::shared_lock<storage::SharedLatch> lock(latch_);
    return network_.numUsers();
}

std::vector<std::size_t> DurableNetwork::shortestPath(std::size_t from, std::size_t to) {
    const std::shared_lock<storage::SharedLatch> lock(latch_);
    return network_.shortestPath(from, to);
}

std::vector<std::size_t> DurableNetwork::distanceUser(std::size_t from, std::size_t& to,
                                                      std::size_t distance) {
    const std::shared_lock<storage::SharedLatch> lock(latch_);
    return network_.distanceUser(from, to, distance);
}

std::vector<std::size_t> DurableNetwork::suggestFriends(std::size_t who, std::size_t& score) {
    const std::shared_lock<storage::SharedLatch> lock(latch_);
    return network_.suggestFriends(who, score);
}

std::vector<std::vector<std::size_t>> DurableNetwork::groups() {
    const std::shared_lock<storage::SharedLatch> lock(latch_);
    return network_.groups();
}

}  // namespace graphstore
