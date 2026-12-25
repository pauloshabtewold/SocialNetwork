#ifndef GRAPHSTORE_STORAGE_PAGE_H
#define GRAPHSTORE_STORAGE_PAGE_H

#include <cstddef>
#include <cstdint>
#include <span>

namespace graphstore::storage {

inline constexpr std::size_t kPageSize = 4096;
inline constexpr std::size_t kPageHeaderSize = 32;

using PageId = std::uint64_t;

enum class PageType : std::uint16_t { Invalid = 0, Meta = 1, UserRecords = 2, FriendRecords = 3 };

using PageSpan = std::span<std::byte, kPageSize>;
using ConstPageSpan = std::span<const std::byte, kPageSize>;

PageType pageType(ConstPageSpan page);
void setPageType(PageSpan page, PageType type);
PageId pageId(ConstPageSpan page);
void setPageId(PageSpan page, PageId id);
std::uint64_t pageLsn(ConstPageSpan page);
void setPageLsn(PageSpan page, std::uint64_t lsn);
std::uint32_t storedChecksum(ConstPageSpan page);

void initPage(PageSpan page, PageId id, PageType type);
void sealChecksum(PageSpan page);
bool checksumMatches(ConstPageSpan page);

}  // namespace graphstore::storage

#endif
