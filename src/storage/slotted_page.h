#ifndef GRAPHSTORE_STORAGE_SLOTTED_PAGE_H
#define GRAPHSTORE_STORAGE_SLOTTED_PAGE_H

#include <cstddef>
#include <cstdint>
#include <span>

#include "storage/page.h"
#include "storage/status.h"

namespace graphstore::storage {

// Slotted page layout after the page header (all integers little-endian):
//   [32,34) slot count
//   [34,36) free-space end, kPageSize on an empty page
//   [36,..) slot array, 4 bytes per slot: record offset u16, record length u16
// Record bytes are packed downward from the end of the page, so the slot
// array and the records grow toward each other and a record keeps a stable
// (page id, slot) address that an index can store.
inline constexpr std::size_t kSlotCountOffset = kPageHeaderSize;
inline constexpr std::size_t kFreeSpaceEndOffset = kPageHeaderSize + 2;
inline constexpr std::size_t kSlotArrayOffset = kPageHeaderSize + 4;
inline constexpr std::size_t kSlotSize = 4;

// Largest record an empty page accepts: 4096 - 36 - 4 = 4056 bytes.
inline constexpr std::size_t kMaxRecordSize = kPageSize - kSlotArrayOffset - kSlotSize;

// A non-owning view over one page. Records are appended, overwritten in place
// with the same length, or removed from the end; there is no general delete
// or compaction, so every record keeps its (page id, slot) address until it is
// overwritten or popped.
class SlottedPage {
public:
    // pre: the bytes behind page outlive this view
    explicit SlottedPage(PageSpan page);

    // post: the page holds no slots and its free-space end is kPageSize
    static void format(PageSpan page);

    std::uint16_t slotCount() const;

    // post: bytes left between the slot array and the records, 0 when the
    //       slot count and free-space end are inconsistent
    std::size_t freeSpace() const;

    // post: the new slot number, or RecordTooLarge when record.size() plus a
    //       4-byte slot exceeds freeSpace()
    Result<std::uint16_t> insert(std::span<const std::byte> record);

    // post: the record bytes, OutOfRange when slot >= slotCount(), or
    //       Corruption when the slot array does not fit the page, the
    //       free-space end lies outside [36 + 4 * slotCount, kPageSize], or
    //       the slot's bytes fall outside the record area [free-space end,
    //       kPageSize); messages name the slot but not the file or page,
    //       which the caller adds
    Result<std::span<const std::byte>> read(std::uint16_t slot) const;

    // post: the slot holds record; OutOfRange when slot >= slotCount(),
    //       InvalidArgument when record.size() differs from the slot's length,
    //       Corruption when the slot fails the read checks; on any error the
    //       page bytes are unchanged
    Status overwrite(std::uint16_t slot, std::span<const std::byte> record);

    // post: the last slot and its record bytes are removed and zeroed: the slot
    //       count drops by 1 and the free-space end moves past the removed
    //       record; OutOfRange on a page with no slots, Corruption when the last
    //       slot's record does not start at the free-space end; on any error
    //       the page bytes are unchanged
    Status popLast();

    // post: Ok when every slot reads and no two records share a byte, or
    //       Corruption naming the first bad slot. Without the overlap check
    //       every slot of a crafted page could name the same bytes, and a
    //       decoder would copy them once per slot.
    Status validate() const;

private:
    struct SlotExtent {
        std::uint16_t slot;
        std::size_t offset;
        std::size_t length;

        std::size_t end() const { return offset + length; }
    };

    std::size_t slotArrayEnd() const;
    SlotExtent slotExtent(std::uint16_t slot) const;

    PageSpan page_;
};

}  // namespace graphstore::storage

#endif
