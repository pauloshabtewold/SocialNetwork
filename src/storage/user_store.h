#ifndef GRAPHSTORE_STORAGE_USER_STORE_H
#define GRAPHSTORE_STORAGE_USER_STORE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "storage/buffer_pool.h"
#include "storage/slotted_page.h"
#include "storage/status.h"

namespace graphstore::storage {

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
//       the file is synced, or the first error. Every record size is checked
//       before the file is opened, so RecordTooLarge leaves an existing file
//       at path untouched. Any later failure, and any crash during the save,
//       leaves the previous file truncated: an atomic replace needs the
//       write-ahead log.
Status saveUsers(const std::string& path, const std::vector<UserRow>& rows,
                 std::size_t cacheBytes);

// post: every row in the store at path, in file order, with friends appended
//       in file order; no partial result on error. Errors: IoError when the
//       file cannot be opened, NotAGraphStoreFile, UnsupportedFormat, or
//       Corruption naming the page; every message starts with path.
Result<std::vector<UserRow>> loadUsers(const std::string& path, std::size_t cacheBytes);

struct RecordLocation {
    PageId page;
    std::uint16_t slot;
};

struct FriendRecordLocation {
    std::uint64_t userId;
    std::uint64_t friendId;
    RecordLocation at;
};

struct StoreContents {
    std::vector<UserRow> rows;
    std::vector<RecordLocation> userLocations;
    std::vector<FriendRecordLocation> friendLocations;
    std::vector<PageId> userPages;
    std::vector<PageId> friendPages;
    std::uint64_t maxPageLsn;
};

Result<StoreContents> readStoreContents(BufferPool& pool, PageId pageCount,
                                        const std::string& path);

std::vector<std::byte> encodeUserRecord(const UserRow& row);

std::array<std::byte, kFriendRecordBytes> encodeFriendRecord(std::uint64_t userId,
                                                             std::uint64_t friendId);

}  // namespace graphstore::storage

#endif
