#include "page.h"

namespace graphstore::storage {

PageType pageType(ConstPageSpan) { return PageType::Invalid; }

void setPageType(PageSpan, PageType) {}

PageId pageId(ConstPageSpan) { return 0; }

void setPageId(PageSpan, PageId) {}

std::uint64_t pageLsn(ConstPageSpan) { return 0; }

void setPageLsn(PageSpan, std::uint64_t) {}

std::uint32_t storedChecksum(ConstPageSpan) { return 0; }

void initPage(PageSpan, PageId, PageType) {}

void sealChecksum(PageSpan) {}

bool checksumMatches(ConstPageSpan) { return false; }

}  // namespace graphstore::storage
