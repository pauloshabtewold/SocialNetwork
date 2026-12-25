#ifndef GRAPHSTORE_DB_NETWORK_STORE_H
#define GRAPHSTORE_DB_NETWORK_STORE_H

#include <cstddef>
#include <iostream>

#include "graph/network.h"

namespace graphstore {

// Buffer pool size for a store save or load: 64 pages of 4096 bytes. A design
// default, not a measured optimum.
inline constexpr std::size_t kDefaultStoreCacheBytes = 64 * 4096;

// Saves users and friendships to a page store file. Posts are not stored;
// they stay on the text path.
// pre: fname is a valid filename
// post: replaces fname atomically and returns 0 with nothing written to diag,
//       or returns -1 with one diag line:
//       - a user whose record exceeds the page limit (a name longer than 4028
//         bytes): "<file>: user <id>: record of <n> bytes exceeds the
//         4056-byte record limit"
//       - a symlink or other non-regular file at fname:
//         "<file>: not a regular file"
//       - a write-ahead log next to the store: "<file>.wal: a write-ahead log
//         exists; write this store through DurableStore"
//       - the file cannot be created: "<file>.tmp: cannot open file: <reason>"
//       - a write, sync or rename fails: a line naming the file it concerns
//       The rows go to <file>.tmp, which is synced and renamed over fname, so
//       any failure or crash leaves the previous file at fname intact.
//       cacheBytes bounds the buffer pool; see BufferPool.
int saveUsersToStore(Network& network, const char* fname, std::ostream& diag = std::cerr,
                     std::size_t cacheBytes = kDefaultStoreCacheBytes);

// pre: fname is a valid filename
// post: appends the users in the store and returns 0 with nothing written to
//       diag, or returns -1 with one diag line per problem:
//       - unreplayed log records: "<file>.wal: holds write-ahead log
//         records; open the store with DurableStore to recover them"
//       - the file cannot be opened: "<file>: cannot open file: <reason>"
//       - the file is not a store: "<file>: not a GraphStore file"
//       - an unknown format: "<file>: unsupported format version <v>" or
//         "<file>: unsupported page size <n>"
//       - a damaged page: "<file>: page <id>: <problem>"
//       - record totals that differ from the meta page: "<file>: the store
//         holds ..."
//       On any of these no user is added, because every record is read
//       before the first user is added. Then, as readUsers does:
//       - a record whose id is not its position in the network:
//         "<file>: user id <id> does not match position <p>"; the load stops
//       - a friend id naming no loaded user is dropped:
//         "<file>: unknown friend id <f> of user <u>"
//       Users added before the load stops stay in the network.
int loadUsersFromStore(Network& network, const char* fname, std::ostream& diag = std::cerr,
                       std::size_t cacheBytes = kDefaultStoreCacheBytes);

}  // namespace graphstore

#endif
