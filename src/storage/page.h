#ifndef GRAPHSTORE_STORAGE_PAGE_H
#define GRAPHSTORE_STORAGE_PAGE_H

#include <cstddef>
#include <cstdint>
#include <span>

namespace graphstore::storage {

// A store file is a sequence of fixed-size pages. 4096 bytes is a design
// constant: the common OS page and SSD sector multiple, and SQLite's default
// page size.
inline constexpr std::size_t kPageSize = 4096;

// Every page starts with this header (all integers little-endian):
//   [0,4)   CRC32 over bytes [4, kPageSize)
//   [4,6)   page type
//   [6,8)   reserved, zero
//   [8,16)  page id, so a read can detect a page written at the wrong offset
//   [16,24) page LSN, 0 until a write-ahead log assigns log sequence numbers
//   [24,32) reserved, zero
inline constexpr std::size_t kPageHeaderSize = 32;

using PageId = std::uint64_t;

// The type field lets index pages share the buffer pool and the log with
// record pages and still be told apart.
enum class PageType : std::uint16_t {
    Invalid = 0,
    Meta = 1,
    UserRecords = 2,
    FriendRecords = 3,
    IndexMeta = 4,
    IndexInternal = 5,
    IndexLeaf = 6,
};

// Index page n of <path>.idx has page id kIndexPageFlag | n, carried in its
// page header and in its log image, so one WAL record can hold pages of both
// files and redo can tell which file an image belongs to.
inline constexpr PageId kIndexPageFlag = PageId{1} << 63;

constexpr bool isIndexPageId(PageId id) {
    return (id & kIndexPageFlag) != 0;
}

// pre: n < kIndexPageFlag
constexpr PageId indexPageId(std::uint64_t n) {
    return kIndexPageFlag | n;
}

// pre: isIndexPageId(id)
constexpr std::uint64_t indexPageNumber(PageId id) {
    return id & ~kIndexPageFlag;
}

using PageSpan = std::span<std::byte, kPageSize>;
using ConstPageSpan = std::span<const std::byte, kPageSize>;

// Little-endian integers at a byte offset, encoded byte by byte: casting a
// struct over the buffer would risk alignment and strict-aliasing UB and make
// the file layout depend on the host.
// pre: offset + sizeof(value) <= bytes.size()
void putU16(std::span<std::byte> bytes, std::size_t offset, std::uint16_t value);
void putU32(std::span<std::byte> bytes, std::size_t offset, std::uint32_t value);
void putU64(std::span<std::byte> bytes, std::size_t offset, std::uint64_t value);
std::uint16_t getU16(std::span<const std::byte> bytes, std::size_t offset);
std::uint32_t getU32(std::span<const std::byte> bytes, std::size_t offset);
std::uint64_t getU64(std::span<const std::byte> bytes, std::size_t offset);

PageType pageType(ConstPageSpan page);
void setPageType(PageSpan page, PageType type);
PageId pageId(ConstPageSpan page);
void setPageId(PageSpan page, PageId id);
std::uint64_t pageLsn(ConstPageSpan page);
void setPageLsn(PageSpan page, std::uint64_t lsn);
std::uint32_t storedChecksum(ConstPageSpan page);

// post: page is all zero except the header's page id and page type
void initPage(PageSpan page, PageId id, PageType type);

// post: bytes [0,4) hold the CRC32 of bytes [4, kPageSize)
void sealChecksum(PageSpan page);

// post: true when the stored CRC32 equals the CRC32 of bytes [4, kPageSize);
//       an all-zero page fails, because the CRC32 of zero bytes is not 0
bool checksumMatches(ConstPageSpan page);

}  // namespace graphstore::storage

#endif
