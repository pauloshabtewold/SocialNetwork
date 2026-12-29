#ifndef GRAPHSTORE_STORAGE_BUFFER_POOL_H
#define GRAPHSTORE_STORAGE_BUFFER_POOL_H

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/status.h"

namespace graphstore::storage {

class BufferPool;
class WriteAheadLog;

// A pinned page handed out by BufferPool. Move-only; the destructor unpins the
// page once and a moved-from guard unpins nothing. A PageGuard must not
// outlive the BufferPool it came from.
class PageGuard {
public:
    PageGuard(const PageGuard&) = delete;
    PageGuard& operator=(const PageGuard&) = delete;
    PageGuard(PageGuard&& other) noexcept;
    PageGuard& operator=(PageGuard&& other) noexcept;
    ~PageGuard();

    // post: the id of the pinned page, still readable after release
    PageId pageId() const;

    // pre: the guard has not been released
    PageSpan data();
    ConstPageSpan constData() const;

    // post: the page is written back before its frame is reused or on flush
    // pre: the guard has not been released
    void markDirty();

    // post: unpins the page; later calls do nothing
    void release();

private:
    friend class BufferPool;
    PageGuard(BufferPool* pool, std::size_t frame, PageId id);

    BufferPool* pool_;
    std::size_t frame_;
    PageId pageId_;
};

// A page cache with a hard size limit. capacityBytes is rounded down to whole
// kPageSize frames, with a floor of one frame. Unpinned frames are evicted in
// least-recently-used order; a pinned frame is never evicted, and when every
// frame is pinned a fetch returns PoolFull, so the pool stays within the limit.
//
// The destructor writes nothing: a destructor cannot report an I/O error, and
// a write-ahead log must order every data-page write after its log record.
// Dirty pages reach disk only through eviction, flushPage or flushAll.
//
// Log before data: with a log attached, a dirty page is written only after the
// log is durable up to the page's LSN, so a crash never leaves a data page
// that no log record can redo. Without a log the pool writes pages as they
// are, which the snapshot save relies on.
//
// Every method may be called from several threads. latch_ guards the page
// table, the frames' metadata, the LRU list, the free list, the log pointer
// and the stats. A miss reads its page outside the latch, into a frame that
// is pinned and marked loading, so readers of other pages are not serialized
// behind one pread and CRC32 check; a fetch that finds its page loading waits
// without a pin and looks it up again. Every fetch counts one hit or one
// miss. PoolFull is returned at once and never waited for.
// Waiting would add an unbounded wait and could deadlock a caller that holds
// a pin while it waits. A dirty eviction victim is written back under the
// latch: dirty frames exist only between a write and the next checkpoint.
//
// A frame's bytes are read through a pinned guard without the latch. They
// are written only by the thread that loads the frame, or by a caller that
// holds the only pins on it (the durable store's writer, which runs alone).
//
// Not copyable or movable, because guards point at the pool.
class BufferPool {
public:
    // diskReads counts reads attempted, including failed ones; diskWrites counts
    // writes that succeeded.
    struct Stats {
        std::uint64_t hits = 0;
        std::uint64_t misses = 0;
        std::uint64_t diskReads = 0;
        std::uint64_t diskWrites = 0;
        std::uint64_t evictions = 0;
    };

    // pre: disk outlives the pool
    BufferPool(DiskManager& disk, std::size_t capacityBytes);
    BufferPool(const BufferPool&) = delete;
    BufferPool& operator=(const BufferPool&) = delete;
    BufferPool(BufferPool&&) = delete;
    BufferPool& operator=(BufferPool&&) = delete;
    ~BufferPool() = default;

    std::size_t frameCount() const;

    // pre: log outlives the pool or is attached again before it is destroyed
    // post: every later page write follows the log-before-data rule above
    void attachLog(WriteAheadLog& log);

    // post: the page pinned in a frame; a read or checksum error is returned
    //       unchanged and leaves no frame holding the page; when a dirty
    //       eviction victim cannot be written, that error is returned and the
    //       victim stays resident and dirty
    Result<PageGuard> fetchPage(PageId id);

    // post: a pinned, dirty, zero-filled page with a fresh id from the
    //       DiskManager and the given type
    Result<PageGuard> newPage(PageType type);

    // post: writes the page when it is resident and dirty; the dirty flag is
    //       cleared only after a successful write
    Status flushPage(PageId id);

    // post: writes every dirty page in ascending page id order and returns the
    //       first error; a page whose write fails stays dirty
    Status flushAll();

    // Observers: none pins a page or changes eviction order, and each reads
    // under the latch. isDirty is false and pinCount is 0 for a page that is
    // not resident. A page being loaded counts as resident.
    std::size_t residentCount() const;
    bool isResident(PageId id) const;
    bool isDirty(PageId id) const;
    std::uint32_t pinCount(PageId id) const;
    // post: a copy of the counters taken under the latch
    Stats stats() const;

private:
    friend class PageGuard;
    using FrameId = std::size_t;

    // Ends the LRU links: no frame before the head or after the tail.
    static constexpr FrameId kNoFrame = std::numeric_limits<FrameId>::max();

    struct FrameMeta {
        PageId page = 0;
        bool dirty = false;
        std::uint32_t pins = 0;
        // Neighbours in the LRU list, valid while inLru, so touch and evict
        // are O(1).
        FrameId lruPrev = kNoFrame;
        FrameId lruNext = kNoFrame;
        bool inLru = false;
        // Set while a miss reads the page outside the latch; the loading
        // thread holds the frame's one pin.
        bool loading = false;
    };

    PageSpan frameData(FrameId frame);
    // pre: latch_ held
    const FrameMeta* residentFrame(PageId id) const;
    // pre: lock holds latch_ and id is not in the page table
    // post: the page read into a claimed frame with lock released during the
    //       read; lock holds latch_ again on return
    Result<PageGuard> loadPage(std::unique_lock<std::mutex>& lock, PageId id);
    // pre: latch_ held
    // post: a frame holding no page, taken from freeFrames_ or evicted from
    //       the head of the LRU list
    Result<FrameId> claimFrame();
    // pre: latch_ held; lruPushBack: frame is not in the list; lruRemove:
    //      frame is in the list
    // post: frame is the tail, or out of the list with its links reset
    void lruPushBack(FrameId frame);
    void lruRemove(FrameId frame);
    // post: the frame's page is on file and clean, or stays dirty on error
    Status writeFrame(FrameId frame);
    // post: Ok once the attached log is durable up to the page's LSN;
    //       Corruption when the page carries an LSN the log never issued
    Status logBeforeData(PageId id, ConstPageSpan page);
    // pre: latch_ held
    // post: maps id to frame and pins it once
    void install(FrameId frame, PageId id, bool dirty);
    // pre: latch_ held
    void pin(FrameId frame);
    // Called by PageGuard; both take latch_.
    void unpin(FrameId frame);
    void markDirty(FrameId frame);

    DiskManager& disk_;
    WriteAheadLog* log_ = nullptr;
    std::vector<std::byte> bytes_;
    std::vector<FrameMeta> frames_;
    std::vector<FrameId> freeFrames_;
    // Unpinned resident frames as a list linked through FrameMeta: the head
    // is the least recently unpinned frame and the next eviction victim, the
    // tail the most recently unpinned one, the order buffer_pool_test.cpp
    // pins. The links live in frames_, so pin and unpin allocate nothing.
    FrameId lruHead_ = kNoFrame;
    FrameId lruTail_ = kNoFrame;
    std::unordered_map<PageId, FrameId> pageTable_;
    Stats stats_;
    mutable std::mutex latch_;
    // Notified when a loading frame finishes, whether its read succeeded or
    // failed.
    std::condition_variable loaded_;
};

}  // namespace graphstore::storage

#endif
