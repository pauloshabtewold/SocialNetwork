#ifndef GRAPHSTORE_STORAGE_SLOTTED_PAGE_H
#define GRAPHSTORE_STORAGE_SLOTTED_PAGE_H

#include <cstddef>
#include <cstdint>
#include <span>

#include "page.h"
#include "status.h"

namespace graphstore::storage {

inline constexpr std::size_t kMaxRecordSize = kPageSize - 36 - 4;

class SlottedPage {
public:
    explicit SlottedPage(PageSpan page);

    static void format(PageSpan page);

    std::uint16_t slotCount() const;
    std::size_t freeSpace() const;
    Result<std::uint16_t> insert(std::span<const std::byte> record);
    Result<std::span<const std::byte>> read(std::uint16_t slot) const;

private:
    PageSpan page_;
};

}  // namespace graphstore::storage

#endif
