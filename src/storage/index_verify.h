#ifndef GRAPHSTORE_STORAGE_INDEX_VERIFY_H
#define GRAPHSTORE_STORAGE_INDEX_VERIFY_H

#include <cstdint>
#include <string>

#include "storage/buffer_pool.h"
#include "storage/index_file.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"

namespace graphstore::storage {

// What a check of <storePath>.idx against the records reads: both pools of
// the open store, the meta the last committed mutation left and the height
// cap the trees were opened with.
struct IndexCheck {
    BufferPool& dataPool;
    BufferPool& indexPool;
    const IndexMeta& meta;
    std::uint16_t maxHeight;
    const std::string& storePath;
    const std::string& indexPath;
};

// post: "<userId>-<friendId>"
std::string pairText(std::uint64_t userId, std::uint64_t friendId);

// post: cause with "<indexPath>: " in front unless its message already
//       names a file of the store at storePath; tree errors name only the
//       page
Status indexFileError(const std::string& storePath, const std::string& indexPath,
                      const Status& cause);

// post: the LSN of data page 0, which every mutation rewrites, so it is the
//       LSN of the last mutation the data file holds
Result<Lsn> dataMetaLsn(BufferPool& dataPool);

// pre: contents was read through check.dataPool
// post: Ok when both trees pass BTree::verify and hold exactly the records
//       of contents (users id -> location, every friendship key) and index
//       page 0 equals check.meta, whose counts, bound LSN and digest match the
//       data file; a difference is Corruption naming check.indexPath and
//       the first key or page that differs. A meta page of another format
//       version or page size is UnsupportedFormat. A failed tree walk keeps
//       its status code, naming check.indexPath unless the message already
//       starts with check.storePath. A failed fetch of index page 0 or data
//       page 0 is returned as the pool reports it
Status verifyIndexAgainst(const IndexCheck& check, const StoreContents& contents);

}  // namespace graphstore::storage

#endif
