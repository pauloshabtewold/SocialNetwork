#include "db/durable_network.h"

#include <utility>
#include <vector>

#include "db/row_convert.h"
#include "storage/user_store.h"

// Store first, memory after: the order that makes the store's Ok the
// durability point of every change.

namespace graphstore {

storage::Result<std::unique_ptr<DurableNetwork>> DurableNetwork::open(
    const std::string& path, storage::DurableOptions options) {
    storage::Result<std::unique_ptr<storage::DurableStore>> opened =
        storage::DurableStore::open(path, options);
    if (!opened.ok()) {
        return opened.status();
    }
    std::unique_ptr<storage::DurableStore> store = std::move(opened).value();
    storage::Result<std::vector<storage::UserRow>> rows = store->readAll();
    if (!rows.ok()) {
        return rows.status();
    }
    Network network;
    for (storage::UserRow& row : rows.value()) {
        const std::size_t position = network.numUsers();
        if (network.addUser(detail::toUser(row)) != 0) {
            return storage::Status(storage::StatusCode::Corruption,
                                   path + ": user record " + std::to_string(position) +
                                       " does not hold id " + std::to_string(position));
        }
    }
    return std::make_unique<DurableNetwork>(OpenKey{}, std::move(store), std::move(network));
}

DurableNetwork::DurableNetwork(OpenKey, std::unique_ptr<storage::DurableStore> store,
                               Network network)
    : store_(std::move(store)), network_(std::move(network)) {}

Network& DurableNetwork::network() {
    return network_;
}

storage::Result<std::size_t> DurableNetwork::addUser(std::string name, std::size_t birthYear,
                                                     std::size_t zip) {
    const std::size_t id = network_.numUsers();
    const storage::Status added = store_->addUser({id, name, birthYear, zip, {}});
    if (!added.ok()) {
        return added;
    }
    network_.addUser(std::make_unique<User>(id, std::move(name), birthYear, zip,
                                            std::vector<std::size_t>{}));
    return id;
}

storage::Status DurableNetwork::addFriendship(std::size_t a, std::size_t b) {
    const storage::Status added = store_->addFriendship(a, b);
    if (added.ok()) {
        network_.getUser(a)->addFriend(b);
        network_.getUser(b)->addFriend(a);
    }
    return added;
}

storage::Status DurableNetwork::removeFriendship(std::size_t a, std::size_t b) {
    const storage::Status removed = store_->removeFriendship(a, b);
    if (removed.ok()) {
        network_.getUser(a)->deleteFriend(b);
        network_.getUser(b)->deleteFriend(a);
    }
    return removed;
}

storage::Status DurableNetwork::replaceWith(Network source) {
    std::vector<storage::UserRow> rows;
    rows.reserve(source.numUsers());
    for (std::size_t id = 0; id < source.numUsers(); ++id) {
        rows.push_back(detail::toRow(*source.getUser(id)));
    }
    const storage::Status replaced = store_->replaceAll(rows);
    if (replaced.ok()) {
        network_ = std::move(source);
    }
    return replaced;
}

storage::Status DurableNetwork::checkpoint() {
    return store_->checkpoint();
}

storage::Status DurableNetwork::close() {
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
    return 0;
}

std::vector<std::size_t> DurableNetwork::shortestPath(std::size_t /*from*/, std::size_t /*to*/) {
    return {};
}

std::vector<std::size_t> DurableNetwork::distanceUser(std::size_t /*from*/, std::size_t& /*to*/,
                                                      std::size_t /*distance*/) {
    return {};
}

std::vector<std::size_t> DurableNetwork::suggestFriends(std::size_t /*who*/,
                                                        std::size_t& /*score*/) {
    return {};
}

std::vector<std::vector<std::size_t>> DurableNetwork::groups() {
    return {};
}

}  // namespace graphstore
