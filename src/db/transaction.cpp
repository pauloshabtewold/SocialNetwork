#include "db/transaction.h"

#include "db/durable_network.h"

namespace graphstore {

namespace {

storage::Status notImplemented() {
    return storage::Status(storage::StatusCode::InvalidArgument,
                           "Transaction is not implemented");
}

}  // namespace

Transaction::Transaction(DurableNetwork& network) : network_(&network) {}

storage::Result<std::size_t> Transaction::addUser(std::string name, std::size_t birthYear,
                                                  std::size_t zip) {
    (void)name;
    (void)birthYear;
    (void)zip;
    return notImplemented();
}

storage::Status Transaction::addFriendship(std::size_t a, std::size_t b) {
    (void)a;
    (void)b;
    return notImplemented();
}

storage::Status Transaction::removeFriendship(std::size_t a, std::size_t b) {
    (void)a;
    (void)b;
    return notImplemented();
}

std::size_t Transaction::changeCount() const {
    return 0;
}

storage::Result<std::size_t> Transaction::commit() {
    return notImplemented();
}

storage::Status Transaction::rollback() {
    return notImplemented();
}

}  // namespace graphstore
