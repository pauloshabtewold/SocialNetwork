#include "db/durable_network.h"

#include <utility>

namespace graphstore {

storage::Result<std::unique_ptr<DurableNetwork>> DurableNetwork::open(const std::string& path,
                                                                      storage::DurableOptions) {
    return storage::Status(storage::StatusCode::IoError,
                           path + ": DurableNetwork::open is not implemented");
}

Network& DurableNetwork::network() { return network_; }

storage::Result<std::size_t> DurableNetwork::addUser(std::string, std::size_t, std::size_t) {
    return storage::Status(storage::StatusCode::IoError, "addUser is not implemented");
}

storage::Status DurableNetwork::addFriendship(std::size_t, std::size_t) {
    return storage::Status(storage::StatusCode::IoError, "addFriendship is not implemented");
}

storage::Status DurableNetwork::removeFriendship(std::size_t, std::size_t) {
    return storage::Status(storage::StatusCode::IoError, "removeFriendship is not implemented");
}

storage::Status DurableNetwork::replaceWith(Network) {
    return storage::Status(storage::StatusCode::IoError, "replaceWith is not implemented");
}

storage::Status DurableNetwork::checkpoint() {
    return storage::Status(storage::StatusCode::IoError, "checkpoint is not implemented");
}

storage::Status DurableNetwork::close() {
    return storage::Status(storage::StatusCode::IoError, "close is not implemented");
}

const storage::RecoveryReport& DurableNetwork::recovery() const { return recovery_; }

}  // namespace graphstore
