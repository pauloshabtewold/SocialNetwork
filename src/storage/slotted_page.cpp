#include "storage/slotted_page.h"

#include <algorithm>
#include <string>
#include <vector>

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
    const std::size_t freeEnd = getU16(page_, kFreeSpaceEndOffset);
    if (freeEnd < arrayEnd || freeEnd > kPageSize) {
        return Status(StatusCode::Corruption, "free-space end " + std::to_string(freeEnd) +
                                                  " lies outside [" + std::to_string(arrayEnd) +
                                                  ", " + std::to_string(kPageSize) + "]");
    }
    const SlotExtent extent = slotExtent(slot);
    if (extent.offset < freeEnd || extent.end() > kPageSize) {
        return Status(StatusCode::Corruption,
                      "slot " + std::to_string(slot) + ": record bytes [" +
                          std::to_string(extent.offset) + ", " + std::to_string(extent.end()) +
                          ") fall outside the record area [" + std::to_string(freeEnd) + ", " +
                          std::to_string(kPageSize) + ")");
    }
    return std::span<const std::byte>(page_.subspan(extent.offset, extent.length));
}

Status SlottedPage::overwrite(std::uint16_t slot, std::span<const std::byte> record) {
    const Result<std::span<const std::byte>> current = read(slot);
    if (!current.ok()) {
        return current.status();
    }
    if (record.size() != current.value().size()) {
        return Status(StatusCode::InvalidArgument,
                      "slot " + std::to_string(slot) + " holds a record of " +
                          std::to_string(current.value().size()) + " bytes, not " +
                          std::to_string(record.size()));
    }
    const SlotExtent extent = slotExtent(slot);
    std::copy(record.begin(), record.end(),
              page_.begin() + static_cast<std::ptrdiff_t>(extent.offset));
    return Status::okStatus();
}

Status SlottedPage::popLast() {
    const std::uint16_t count = slotCount();
    if (count == 0) {
        return Status(StatusCode::OutOfRange, "the page has no slots to remove");
    }
    const std::uint16_t last = static_cast<std::uint16_t>(count - 1);
    const Result<std::span<const std::byte>> record = read(last);
    if (!record.ok()) {
        return record.status();
    }
    const SlotExtent extent = slotExtent(last);
    const std::size_t freeEnd = getU16(page_, kFreeSpaceEndOffset);
    if (extent.offset != freeEnd) {
        return Status(StatusCode::Corruption,
                      "slot " + std::to_string(last) + ": record starts at " +
                          std::to_string(extent.offset) + ", not at the free-space end " +
                          std::to_string(freeEnd));
    }
    const auto recordBytes = page_.subspan(extent.offset, extent.length);
    std::fill(recordBytes.begin(), recordBytes.end(), std::byte{0});
    const auto slotBytes = page_.subspan(kSlotArrayOffset + kSlotSize * last, kSlotSize);
    std::fill(slotBytes.begin(), slotBytes.end(), std::byte{0});
    putU16(page_, kSlotCountOffset, last);
    putU16(page_, kFreeSpaceEndOffset, static_cast<std::uint16_t>(extent.end()));
    return Status::okStatus();
}

Status SlottedPage::validate() const {
    std::vector<SlotExtent> extents;
    extents.reserve(slotCount());
    for (std::uint16_t slot = 0; slot < slotCount(); ++slot) {
        const Result<std::span<const std::byte>> record = read(slot);
        if (!record.ok()) {
            return record.status();
        }
        extents.push_back(slotExtent(slot));
    }
    std::ranges::sort(extents, [](const SlotExtent& a, const SlotExtent& b) {
        return a.offset != b.offset ? a.offset < b.offset : a.length < b.length;
    });
    for (std::size_t i = 1; i < extents.size(); ++i) {
        const SlotExtent& before = extents[i - 1];
        const SlotExtent& after = extents[i];
        if (before.end() > after.offset) {
            return Status(StatusCode::Corruption,
                          "slot " + std::to_string(after.slot) + ": record bytes [" +
                              std::to_string(after.offset) + ", " + std::to_string(after.end()) +
                              ") overlap slot " + std::to_string(before.slot) +
                              "'s record bytes [" + std::to_string(before.offset) + ", " +
                              std::to_string(before.end()) + ")");
        }
    }
    return Status::okStatus();
}

SlottedPage::SlotExtent SlottedPage::slotExtent(std::uint16_t slot) const {
    const std::size_t slotPos = kSlotArrayOffset + kSlotSize * slot;
    return SlotExtent{slot, getU16(page_, slotPos), getU16(page_, slotPos + 2)};
}

}  // namespace graphstore::storage
