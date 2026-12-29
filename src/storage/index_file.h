#ifndef GRAPHSTORE_STORAGE_INDEX_FILE_H
#define GRAPHSTORE_STORAGE_INDEX_FILE_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "storage/btree.h"
#include "storage/buffer_pool.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"

namespace graphstore::storage {

// The index file <store>.idx: a page file of first id kIndexPageFlag whose
// page 0 is the index meta page and whose other pages are the nodes of two
// B+ trees, the users tree (user id -> record page and slot) and the
// friendships tree ((user id, friend id) keys). It is derived data: the
// records are authoritative, so a missing index or one bound to other
// records is rebuilt from them.
//
// Index meta page fields after the page header (all integers little-endian,
// reserved bytes zero):
//   [32,40)   magic, the 8 ASCII bytes GRAPHIDX
//   [40,44)   format version u32
//   [44,48)   page size u32
//   [48,56)   bound data LSN u64: data page 0's LSN when the index was last
//             written
//   [56,64)   user record count u64
//   [64,72)   friendship record count u64
//   [72,80)   users root page id
//   [80,82)   users height u16
//   [88,96)   users entry count u64
//   [96,104)  friendships root page id
//   [104,106) friendships height u16
//   [112,120) friendships entry count u64
//   [120,128) record digest u64 (recordDigest)
inline constexpr std::string_view kIndexMagic = "GRAPHIDX";
inline constexpr std::uint32_t kIndexFormatVersion = 1;
inline constexpr std::size_t kIndexMagicOffset = kPageHeaderSize;
inline constexpr std::size_t kIndexVersionOffset = kPageHeaderSize + 8;
inline constexpr std::size_t kIndexPageSizeOffset = kPageHeaderSize + 12;
inline constexpr std::size_t kIndexBoundLsnOffset = kPageHeaderSize + 16;
inline constexpr std::size_t kIndexUserCountOffset = kPageHeaderSize + 24;
inline constexpr std::size_t kIndexFriendCountOffset = kPageHeaderSize + 32;
inline constexpr std::size_t kIndexUsersRootOffset = kPageHeaderSize + 40;
inline constexpr std::size_t kIndexFriendsRootOffset = kPageHeaderSize + 64;
inline constexpr std::size_t kIndexDigestOffset = kPageHeaderSize + 88;

// What binds an index to its records and where its trees live. LSN and
// counts alone cannot tell two snapshots of equal counts apart, because every
// snapshot leaves all data page LSNs 0; the digest depends on the records.
struct IndexMeta {
    Lsn boundDataLsn = 0;
    std::uint64_t userCount = 0;
    std::uint64_t friendCount = 0;
    TreeRoot users;
    TreeRoot friends;
    std::uint64_t recordDigest = 0;

    bool operator==(const IndexMeta&) const = default;
};

// post: storePath + ".idx", the index that belongs to the store at storePath
std::string indexPathFor(const std::string& storePath);

// The record digest is the wrapping u64 sum of one term per user record and
// one per directed friendship record. A sum is order independent, so a
// mutation adjusts it by adding or subtracting terms. Friendship terms carry
// no location and user records never move, so record moves change no term.
// post: mix(mix(id + 0x9E3779B97F4A7C15) ^ ((page << 16) | slot)), mix being
//       the splitmix64 finalizer
std::uint64_t userDigestTerm(std::uint64_t id, RecordLocation at);
// post: mix(mix(userId + 2 * 0x9E3779B97F4A7C15) ^ friendId)
std::uint64_t friendDigestTerm(std::uint64_t userId, std::uint64_t friendId);
// pre: contents.rows[i] is stored at contents.userLocations[i]
// post: the digest of every user and friendship record of contents
std::uint64_t recordDigest(const StoreContents& contents);

// post: the friendships tree keys of every friendship record of contents,
//       ascending
std::vector<IndexKey> sortedFriendKeys(const StoreContents& contents);

// post: the users tree value of a record location: page u64 then slot u16
IndexValue encodeLocation(RecordLocation at);
// pre: value.size() == valueWidth(TreeKind::Users)
RecordLocation decodeLocation(std::span<const std::byte> value);

// post: the meta of page; Corruption "<idxPath>: not a GraphStore index file"
//       for another page type or magic, UnsupportedFormat naming another
//       version or page size
Result<IndexMeta> decodeIndexMeta(ConstPageSpan page, const std::string& idxPath);

// post: page holds meta and the magic, version and page size; its header and
//       every reserved byte are left as initPage set them
void encodeIndexMeta(PageSpan page, const IndexMeta& meta);

// The two points of an index build after which a crash leaves a distinct
// file state.
enum class IndexBuildStep {
    TempSynced,
    Renamed,
};

// A read-only NodeAccess over a buffer pool of an index file, for lookups and
// verify. read pins a page only for the copy. view keeps the last viewed page
// pinned until the next view or read, or until the reader is destroyed, and
// returns the frame bytes, so a reader holds at most one pin.
class PoolNodeReader : public NodeAccess {
public:
    // pre: pool outlives the reader
    explicit PoolNodeReader(BufferPool& pool);

    Status read(PageId id, PageSpan out) override;
    // post: the bytes of page id in its pool frame, pinned until the next
    //       view or read or the reader's destruction; scratch is not used
    Result<ConstPageSpan> view(PageId id, PageSpan scratch) override;
    // post: InvalidArgument; lookups never change a node
    Result<PageSpan> modify(PageId id) override;
    // post: InvalidArgument; lookups never change a node
    Result<PageSpan> create(PageType type) override;

private:
    BufferPool& pool_;
    std::optional<PageGuard> held_;
};

// pre: contents was read from the store at storePath and its user ids are
//      0..n-1 in file order with no friendship twice
// post: <storePath>.idx holds the index of contents bound to dataMetaLsn,
//       written as <storePath>.idx.tmp (a stale one removed first, then
//       created exclusively) through a BufferPool of cacheBytes with no log,
//       synced, and renamed over <storePath>.idx with the directory synced,
//       so <storePath>.idx is the old file or the complete new one at every
//       moment; afterStep, when set, is called after each step and a non-Ok
//       return stops the build there and is returned
Status buildIndexFile(const std::string& storePath, const StoreContents& contents,
                      Lsn dataMetaLsn, std::size_t cacheBytes,
                      const std::function<Status(IndexBuildStep)>& afterStep = {});

}  // namespace graphstore::storage

#endif
