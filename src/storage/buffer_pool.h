#ifndef GRAPHSTORE_STORAGE_BUFFER_POOL_H
#define GRAPHSTORE_STORAGE_BUFFER_POOL_H

#include <cstddef>
#include <cstdint>

#include "disk_manager.h"
#include "page.h"
#include "status.h"

namespace graphstore::storage {

class BufferPool;

// A PageGuard must not outlive its BufferPool. The pool is single-threaded with
// all state per instance so milestone 5 can add latches as frame members.
class PageGuard {
public:
    PageGuard(const PageGuard&) = delete;
    PageGuard& operator=(const PageGuard&) = delete;
    PageGuard(PageGuard&& other) noexcept;
    PageGuard& operator=(PageGuard&& other) noexcept;
    ~PageGuard();

    PageId pageId() const;
    PageSpan data();
    ConstPageSpan constData() const;
    void markDirty();
    void release();

private:
    friend class BufferPool;
    PageGuard(BufferPool* pool, std::size_t frame, PageId page, std::byte* bytes);

    BufferPool* pool_ = nullptr;
    std::size_t frame_ = 0;
    PageId page_ = 0;
    std::byte* bytes_ = nullptr;
};

class BufferPool {
public:
    struct Stats {
        std::uint64_t hits = 0;
        std::uint64_t misses = 0;
        std::uint64_t diskReads = 0;
        std::uint64_t diskWrites = 0;
        std::uint64_t evictions = 0;
    };

    BufferPool(DiskManager& disk, std::size_t capacityBytes);
    BufferPool(const BufferPool&) = delete;
    BufferPool& operator=(const BufferPool&) = delete;
    BufferPool(BufferPool&&) = delete;
    BufferPool& operator=(BufferPool&&) = delete;
    ~BufferPool();

    std::size_t frameCount() const;
    Result<PageGuard> fetchPage(PageId id);
    Result<PageGuard> newPage(PageType type);
    Status flushPage(PageId id);
    Status flushAll();
    std::size_t residentCount() const;
    bool isResident(PageId id) const;
    bool isDirty(PageId id) const;
    std::uint32_t pinCount(PageId id) const;
    const Stats& stats() const;

private:
    DiskManager& disk_;
    Stats stats_;
};

}  // namespace graphstore::storage

#endif
