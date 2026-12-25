#include "slotted_page.h"

namespace graphstore::storage {

SlottedPage::SlottedPage(PageSpan page) : page_(page) {}

void SlottedPage::format(PageSpan) {}

std::uint16_t SlottedPage::slotCount() const { return 0; }

std::size_t SlottedPage::freeSpace() const { return 0; }

Result<std::uint16_t> SlottedPage::insert(std::span<const std::byte>) {
    return Status(StatusCode::IoError, {});
}

Result<std::span<const std::byte>> SlottedPage::read(std::uint16_t) const {
    return Status(StatusCode::IoError, {});
}

}  // namespace graphstore::storage
