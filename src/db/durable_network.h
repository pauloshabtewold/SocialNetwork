#ifndef GRAPHSTORE_DB_DURABLE_NETWORK_H
#define GRAPHSTORE_DB_DURABLE_NETWORK_H

#include <cstddef>
#include <memory>
#include <string>

#include "graph/network.h"
#include "storage/durable_store.h"
#include "storage/recovery.h"
#include "storage/status.h"

namespace graphstore {

class DurableNetwork {
public:
    static storage::Result<std::unique_ptr<DurableNetwork>> open(
        const std::string& path, storage::DurableOptions options = {});

    DurableNetwork(const DurableNetwork&) = delete;
    DurableNetwork& operator=(const DurableNetwork&) = delete;
    ~DurableNetwork() = default;

    // Reads only: a mutation made directly on the returned Network is not
    // durable.
    Network& network();

    storage::Result<std::size_t> addUser(std::string name, std::size_t birthYear,
                                         std::size_t zip);
    storage::Status addFriendship(std::size_t a, std::size_t b);
    storage::Status removeFriendship(std::size_t a, std::size_t b);
    storage::Status replaceWith(Network source);
    storage::Status checkpoint();
    storage::Status close();
    const storage::RecoveryReport& recovery() const;

private:
    DurableNetwork() = default;

    Network network_;
    storage::RecoveryReport recovery_{};
};

}  // namespace graphstore

#endif
