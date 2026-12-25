#include "buffer_pool.h"

namespace graphstore::storage {

PageGuard::PageGuard(BufferPool* pool, std::size_t frame, PageId page, std::byte* bytes)
    : pool_(pool), frame_(frame), page_(page), bytes_(bytes) {}

PageGuard::PageGuard(PageGuard&& other) noexcept
    : pool_(other.pool_), frame_(other.frame_), page_(other.page_), bytes_(other.bytes_) {
    other.pool_ = nullptr;
}

PageGuard& PageGuard::operator=(PageGuard&&) noexcept { return *this; }

PageGuard::~PageGuard() = default;

PageId PageGuard::pageId() const { return page_; }

PageSpan PageGuard::data() { return PageSpan(bytes_, kPageSize); }

ConstPageSpan PageGuard::constData() const { return ConstPageSpan(bytes_, kPageSize); }

void PageGuard::markDirty() {}

void PageGuard::release() {}

BufferPool::BufferPool(DiskManager& disk, std::size_t) : disk_(disk) {}

BufferPool::~BufferPool() = default;

std::size_t BufferPool::frameCount() const { return 0; }

Result<PageGuard> BufferPool::fetchPage(PageId) {
    return Status(StatusCode::IoError, disk_.path());
}

Result<PageGuard> BufferPool::newPage(PageType) { return Status(StatusCode::IoError, {}); }

Status BufferPool::flushPage(PageId) { return Status(StatusCode::IoError, {}); }

Status BufferPool::flushAll() { return Status(StatusCode::IoError, {}); }

std::size_t BufferPool::residentCount() const { return 0; }

bool BufferPool::isResident(PageId) const { return false; }

bool BufferPool::isDirty(PageId) const { return false; }

std::uint32_t BufferPool::pinCount(PageId) const { return 0; }

const BufferPool::Stats& BufferPool::stats() const { return stats_; }

}  // namespace graphstore::storage
