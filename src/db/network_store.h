#ifndef GRAPHSTORE_DB_NETWORK_STORE_H
#define GRAPHSTORE_DB_NETWORK_STORE_H

#include <cstddef>
#include <iostream>

#include "graph/network.h"

namespace graphstore {

inline constexpr std::size_t kDefaultStoreCacheBytes = 64 * 4096;

int saveUsersToStore(Network& network, const char* fname, std::ostream& diag = std::cerr,
                     std::size_t cacheBytes = kDefaultStoreCacheBytes);

int loadUsersFromStore(Network& network, const char* fname, std::ostream& diag = std::cerr,
                       std::size_t cacheBytes = kDefaultStoreCacheBytes);

}  // namespace graphstore

#endif
