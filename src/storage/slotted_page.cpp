#include "storage/slotted_page.h"

#include <algorithm>
#include <string>

// Slot array and record area arithmetic for the layout in slotted_page.h.

namespace graphstore::storage {

SlottedPage::SlottedPage(PageSpan page) : page_(page) {}

void SlottedPage::format(PageSpan page) {
    putU16(page, kSlotCountOffset, 0);
    putU16(page, kFreeSpaceEndOffset, static_cast<std::uint16_t>(kPageSize));
}

std::uint16_t SlottedPage::slotCount() const {
    return getU16(page_, kSlotCountOffset);
}

std::size_t SlottedPage::slotArrayEnd() const {
    return kSlotArrayOffset + kSlotSize * static_cast<std::size_t>(slotCount());
}

std::size_t SlottedPage::freeSpace() const {
    const std::size_t freeEnd = getU16(page_, kFreeSpaceEndOffset);
    const std::size_t arrayEnd = slotArrayEnd();
    if (freeEnd > kPageSize || arrayEnd > freeEnd) {
        return 0;
    }
    return freeEnd - arrayEnd;
}

Result<std::uint16_t> SlottedPage::insert(std::span<const std::byte> record) {
    const std::size_t available = freeSpace();
    if (record.size() + kSlotSize > available) {
        return Status(StatusCode::RecordTooLarge,
                      "record of " + std::to_string(record.size()) + " bytes does not fit in the " +
                          std::to_string(available) + " free bytes of the page");
    }
    const std::uint16_t slot = slotCount();
    const std::size_t freeEnd = getU16(page_, kFreeSpaceEndOffset);
    const std::size_t offset = freeEnd - record.size();
    std::copy(record.begin(), record.end(), page_.begin() + static_cast<std::ptrdiff_t>(offset));

    const std::size_t slotPos = kSlotArrayOffset + kSlotSize * slot;
    putU16(page_, slotPos, static_cast<std::uint16_t>(offset));
    putU16(page_, slotPos + 2, static_cast<std::uint16_t>(record.size()));
    putU16(page_, kSlotCountOffset, static_cast<std::uint16_t>(slot + 1));
    putU16(page_, kFreeSpaceEndOffset, static_cast<std::uint16_t>(offset));
    return slot;
}

Result<std::span<const std::byte>> SlottedPage::read(std::uint16_t slot) const {
    const std::uint16_t count = slotCount();
    if (slot >= count) {
        return Status(StatusCode::OutOfRange, "slot " + std::to_string(slot) +
                                                  " is past the slot count " +
                                                  std::to_string(count));
    }
    // Every bound is checked so a damaged or misread page becomes a
    // Corruption status rather than an out-of-bounds read.
    const std::size_t arrayEnd = slotArrayEnd();
    if (arrayEnd > kPageSize) {
        return Status(StatusCode::Corruption, "slot count " + std::to_string(count) +
                                                  " does not fit in the page");
    }
    const std::size_t slotPos = kSlotArrayOffset + kSlotSize * slot;
    const std::size_t offset = getU16(page_, slotPos);
    const std::size_t length = getU16(page_, slotPos + 2);
    if (offset < arrayEnd || offset + length > kPageSize) {
        return Status(StatusCode::Corruption,
                      "slot " + std::to_string(slot) + ": record bytes [" + std::to_string(offset) +
                          ", " + std::to_string(offset + length) +
                          ") fall outside the record area");
    }
    return std::span<const std::byte>(page_.subspan(offset, length));
}

}  // namespace graphstore::storage
