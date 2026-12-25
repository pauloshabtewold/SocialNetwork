#ifndef GRAPHSTORE_STORAGE_USER_STORE_H
#define GRAPHSTORE_STORAGE_USER_STORE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "storage/page.h"
#include "storage/slotted_page.h"
#include "storage/status.h"

namespace graphstore::storage {

class BufferPool;

// One user as the store sees it. Storage knows nothing about Network or User;
// src/db converts between the two.
struct UserRow {
    std::uint64_t id = 0;
    std::string name;
    std::uint64_t birthYear = 0;
    std::uint64_t zip = 0;
    std::vector<std::uint64_t> friends;

    bool operator==(const UserRow&) const = default;
};

// A user record is id u64, birth year u64, zip u64, name length u32, then the
// name bytes: 28 + name length bytes.
inline constexpr std::size_t kUserRecordFixedBytes = 28;
// Longest name that keeps a user record within kMaxRecordSize: 4056 - 28 = 4028.
inline constexpr std::size_t kMaxNameBytes = kMaxRecordSize - kUserRecordFixedBytes;
// A friendship record is user id u64 then friend id u64, one per entry of a
// user's friend list in list order. Separate records keep a user record's size
// bounded by its name alone; a friend list inside the user record would cap a
// user at (4056 - 28) / 8 = 503 friends.
inline constexpr std::size_t kFriendRecordBytes = 16;

// Store file layout: page 0 is the meta page, then every UserRecords page,
// then every FriendRecords page. Meta page fields after the page header:
//   [32,40) magic, the 8 ASCII bytes GRAPHSTR
//   [40,44) format version u32
//   [44,48) page size u32
//   [48,56) user record count u64
//   [56,64) friendship record count u64
inline constexpr std::string_view kStoreMagic = "GRAPHSTR";
inline constexpr std::uint32_t kStoreFormatVersion = 1;
inline constexpr std::size_t kMetaMagicOffset = kPageHeaderSize;
inline constexpr std::size_t kMetaVersionOffset = kPageHeaderSize + 8;
inline constexpr std::size_t kMetaPageSizeOffset = kPageHeaderSize + 12;
inline constexpr std::size_t kMetaUserCountOffset = kPageHeaderSize + 16;
inline constexpr std::size_t kMetaFriendCountOffset = kPageHeaderSize + 24;

// post: Ok once every row is written through a BufferPool of cacheBytes and
//       the store at path is replaced atomically: the rows go to path + ".tmp",
//       which is synced and renamed over path, and then the directory is
//       synced. A failure or a crash at any moment leaves path holding either
//       the complete previous file or the complete new one. Every record size
//       is checked before anything is written (RecordTooLarge). A symlink or
//       other non-regular file at path is refused with IoError
//       "<path>: not a regular file", and an existing <path>.wal with
//       InvalidArgument naming it: a snapshot written under a live log would
//       have the log's older images replayed onto it. Both refusals leave path
//       untouched.
Status saveUsers(const std::string& path, const std::vector<UserRow>& rows,
                 std::size_t cacheBytes);

// post: every row in the store at path, in file order, with friends appended
//       in file order; no partial result on error. Errors: NeedsRecovery
//       naming <path>.wal when that file is longer than kWalHeaderSize, so
//       confirmed changes in the log are never silently hidden; IoError when
//       the file cannot be opened, NotAGraphStoreFile, UnsupportedFormat, or
//       Corruption naming the page; every message starts with the file path.
Result<std::vector<UserRow>> loadUsers(const std::string& path, std::size_t cacheBytes);

// post: RecordTooLarge "<path>: user <id>: ..." naming the first row whose
//       user record cannot fit an empty page, otherwise Ok
Status checkRecordSizes(const std::string& path, const std::vector<UserRow>& rows);

// The points of an atomic snapshot save after which a crash leaves a
// distinct file state.
enum class SnapshotStep {
    TempSynced,
    IndexRemoved,
    Renamed,
};

// The atomic save behind saveUsers, without the <path>.wal check, for the
// durable store that owns that log.
// pre: every record size passed checkRecordSizes
// post: as saveUsers; after the temp file is synced and before it is renamed
//       over path, <path>.idx is removed (when present) and the directory
//       synced, so no index of other records ever sits beside the new file:
//       every crash state is the old file with its index, the old file with
//       no index, or the new file with no index, and a missing index is
//       rebuilt at open. afterStep, when set, is called after each step and a
//       non-Ok return stops the save there and is returned, leaving the files
//       as a crash at that step would
Status writeSnapshotAtomically(const std::string& path, const std::vector<UserRow>& rows,
                               std::size_t cacheBytes,
                               const std::function<Status(SnapshotStep)>& afterStep = {});

// Address of one record: the page and slot that hold it.
struct RecordLocation {
    PageId page = 0;
    std::uint16_t slot = 0;

    bool operator==(const RecordLocation&) const = default;
};

struct FriendRecordLocation {
    std::uint64_t userId = 0;
    std::uint64_t friendId = 0;
    RecordLocation at;
};

// A decoded store with the address of every record, for the durable store's
// in-memory index.
struct StoreContents {
    std::vector<UserRow> rows;
    std::vector<RecordLocation> userLocations;
    std::vector<FriendRecordLocation> friendLocations;
    std::vector<PageId> userPages;
    std::vector<PageId> friendPages;
    // Largest page LSN over every page including page 0, and the page that
    // carries it.
    std::uint64_t maxPageLsn = 0;
    PageId maxPageLsnPage = 0;
};

// pre: pool reads the store file at path, which has pageCount pages
// post: as loadUsers, with every record location, the user and friend page
//       lists in file order and the largest page LSN; the same validation,
//       error codes and messages as loadUsers
Result<StoreContents> readStoreContents(BufferPool& pool, PageId pageCount,
                                        const std::string& path);

// post: the user record bytes of row (28 + name length bytes)
std::vector<std::byte> encodeUserRecord(const UserRow& row);

// post: the row of a user record with friends empty, or Corruption
//       "<path>: page <page>: malformed user record in slot <slot>", the
//       loader's message, so the loader and the lookups decode one way
Result<UserRow> decodeUserRecord(std::span<const std::byte> record, const std::string& path,
                                 PageId page, std::uint16_t slot);

// post: the 16 friendship record bytes: userId u64 then friendId u64
std::array<std::byte, kFriendRecordBytes> encodeFriendRecord(std::uint64_t userId,
                                                             std::uint64_t friendId);

}  // namespace graphstore::storage

#endif
