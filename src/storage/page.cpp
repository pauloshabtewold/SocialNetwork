#include "storage/page.h"

#include <algorithm>

#include "storage/crc32.h"

// Header field accessors and checksum sealing; the layout is in page.h.

namespace graphstore::storage {

namespace {

constexpr std::size_t kChecksumOffset = 0;
constexpr std::size_t kChecksumBytes = 4;
constexpr std::size_t kPageTypeOffset = 4;
constexpr std::size_t kPageIdOffset = 8;
constexpr std::size_t kPageLsnOffset = 16;

template <typename T>
void putLittleEndian(std::span<std::byte> bytes, std::size_t offset, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bytes[offset + i] = static_cast<std::byte>((value >> (8 * i)) & 0xFFu);
    }
}

template <typename T>
T getLittleEndian(std::span<const std::byte> bytes, std::size_t offset) {
    T value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        value = static_cast<T>(value | (static_cast<T>(bytes[offset + i]) << (8 * i)));
    }
    return value;
}

std::uint32_t computeChecksum(ConstPageSpan page) {
    return crc32(page.subspan(kChecksumBytes));
}

}  // namespace

void putU16(std::span<std::byte> bytes, std::size_t offset, std::uint16_t value) {
    putLittleEndian(bytes, offset, value);
}

void putU32(std::span<std::byte> bytes, std::size_t offset, std::uint32_t value) {
    putLittleEndian(bytes, offset, value);
}

void putU64(std::span<std::byte> bytes, std::size_t offset, std::uint64_t value) {
    putLittleEndian(bytes, offset, value);
}

std::uint16_t getU16(std::span<const std::byte> bytes, std::size_t offset) {
    return getLittleEndian<std::uint16_t>(bytes, offset);
}

std::uint32_t getU32(std::span<const std::byte> bytes, std::size_t offset) {
    return getLittleEndian<std::uint32_t>(bytes, offset);
}

std::uint64_t getU64(std::span<const std::byte> bytes, std::size_t offset) {
    return getLittleEndian<std::uint64_t>(bytes, offset);
}

PageType pageType(ConstPageSpan page) {
    return static_cast<PageType>(getU16(page, kPageTypeOffset));
}

void setPageType(PageSpan page, PageType type) {
    putU16(page, kPageTypeOffset, static_cast<std::uint16_t>(type));
}

PageId pageId(ConstPageSpan page) {
    return getU64(page, kPageIdOffset);
}

void setPageId(PageSpan page, PageId id) {
    putU64(page, kPageIdOffset, id);
}

std::uint64_t pageLsn(ConstPageSpan page) {
    return getU64(page, kPageLsnOffset);
}

void setPageLsn(PageSpan page, std::uint64_t lsn) {
    putU64(page, kPageLsnOffset, lsn);
}

std::uint32_t storedChecksum(ConstPageSpan page) {
    return getU32(page, kChecksumOffset);
}

void initPage(PageSpan page, PageId id, PageType type) {
    std::fill(page.begin(), page.end(), std::byte{0});
    setPageType(page, type);
    setPageId(page, id);
}

void sealChecksum(PageSpan page) {
    putU32(page, kChecksumOffset, computeChecksum(page));
}

bool checksumMatches(ConstPageSpan page) {
    return storedChecksum(page) == computeChecksum(page);
}

}  // namespace graphstore::storage
