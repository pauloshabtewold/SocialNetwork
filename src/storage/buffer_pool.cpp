#include "storage/buffer_pool.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <utility>

#include "storage/wal.h"

// A resident page is in exactly one of two states: pinned (pins > 0, not in
// the LRU list) or unpinned (in the LRU list). pin and unpin move it between
// them. A loading page
// is pinned by the thread reading it, so it is never an eviction victim.

namespace graphstore::storage {

PageGuard::PageGuard(BufferPool* pool, std::size_t frame, PageId id)
    : pool_(pool), frame_(frame), pageId_(id) {}

PageGuard::PageGuard(PageGuard&& other) noexcept
    : pool_(std::exchange(other.pool_, nullptr)), frame_(other.frame_), pageId_(other.pageId_) {}

PageGuard& PageGuard::operator=(PageGuard&& other) noexcept {
    if (this != &other) {
        release();
        pool_ = std::exchange(other.pool_, nullptr);
        frame_ = other.frame_;
        pageId_ = other.pageId_;
    }
    return *this;
}

PageGuard::~PageGuard() {
    release();
}

PageId PageGuard::pageId() const {
    return pageId_;
}

PageSpan PageGuard::data() {
    return pool_->frameData(frame_);
}

ConstPageSpan PageGuard::constData() const {
    return pool_->frameData(frame_);
}

void PageGuard::markDirty() {
    pool_->markDirty(frame_);
}

void PageGuard::release() {
    if (pool_ != nullptr) {
        pool_->unpin(frame_);
        pool_ = nullptr;
    }
}

BufferPool::BufferPool(DiskManager& disk, std::size_t capacityBytes)
    : disk_(disk) {
    const std::size_t frames = std::max<std::size_t>(1, capacityBytes / kPageSize);
    bytes_.resize(frames * kPageSize);
    frames_.resize(frames);
    // Reversed so frames are handed out in ascending order.
    for (FrameId f = frames; f > 0; --f) {
        freeFrames_.push_back(f - 1);
    }
}

std::size_t BufferPool::frameCount() const {
    return frames_.size();
}

void BufferPool::attachLog(WriteAheadLog& log) {
    const std::lock_guard<std::mutex> lock(latch_);
    log_ = &log;
}

PageSpan BufferPool::frameData(FrameId frame) {
    return PageSpan(bytes_.data() + frame * kPageSize, kPageSize);
}

const BufferPool::FrameMeta* BufferPool::residentFrame(PageId id) const {
    const auto it = pageTable_.find(id);
    return it == pageTable_.end() ? nullptr : &frames_[it->second];
}

Result<PageGuard> BufferPool::fetchPage(PageId id) {
    std::unique_lock<std::mutex> lock(latch_);
    for (;;) {
        const auto it = pageTable_.find(id);
        if (it == pageTable_.end()) {
            return loadPage(lock, id);
        }
        const FrameId frame = it->second;
        if (!frames_[frame].loading) {
            ++stats_.hits;
            pin(frame);
            return PageGuard(this, frame, id);
        }
        // Waiting without a pin means a failed load leaves nothing pinned for
        // this thread; after the wakeup the page is looked up again, and a
        // failed load is retried here with this fetch's own read.
        loaded_.wait(lock);
    }
}

Result<PageGuard> BufferPool::loadPage(std::unique_lock<std::mutex>& lock, PageId id) {
    ++stats_.misses;
    Result<FrameId> claimed = claimFrame();
    if (!claimed.ok()) {
        return claimed.status();
    }
    const FrameId frame = claimed.value();
    ++stats_.diskReads;
    install(frame, id, false);
    frames_[frame].loading = true;
    // The read runs outside the latch so a pread and CRC32 check do not
    // serialize readers of other pages. Retaking the latch afterwards
    // publishes the frame's bytes to every thread that later pins it.
    lock.unlock();
    const Status read = disk_.readPage(id, frameData(frame));
    lock.lock();
    FrameMeta& meta = frames_[frame];
    meta.loading = false;
    loaded_.notify_all();
    if (!read.ok()) {
        pageTable_.erase(id);
        meta.pins = 0;
        freeFrames_.push_back(frame);
        return read;
    }
    return PageGuard(this, frame, id);
}

Result<PageGuard> BufferPool::newPage(PageType type) {
    const std::lock_guard<std::mutex> lock(latch_);
    // The frame is claimed before the id so a PoolFull leaves the file's page
    // count unchanged.
    Result<FrameId> claimed = claimFrame();
    if (!claimed.ok()) {
        return claimed.status();
    }
    const FrameId frame = claimed.value();
    const PageId id = disk_.allocatePage();
    initPage(frameData(frame), id, type);
    install(frame, id, true);
    return PageGuard(this, frame, id);
}

Result<BufferPool::FrameId> BufferPool::claimFrame() {
    if (!freeFrames_.empty()) {
        const FrameId frame = freeFrames_.back();
        freeFrames_.pop_back();
        return frame;
    }
    if (lruHead_ == kNoFrame) {
        return Status(StatusCode::PoolFull,
                      "buffer pool: all " + std::to_string(frames_.size()) + " frames are pinned");
    }
    const FrameId victim = lruHead_;
    FrameMeta& meta = frames_[victim];
    if (meta.dirty) {
        // On a failed write the victim keeps its frame, its bytes and its
        // dirty flag, so no modification is lost.
        const Status written = writeFrame(victim);
        if (!written.ok()) {
            return written;
        }
    }
    lruRemove(victim);
    pageTable_.erase(meta.page);
    ++stats_.evictions;
    return victim;
}

Status BufferPool::writeFrame(FrameId frame) {
    FrameMeta& meta = frames_[frame];
    if (log_ != nullptr) {
        const Status ordered = logBeforeData(meta.page, frameData(frame));
        if (!ordered.ok()) {
            return ordered;
        }
    }
    const Status written = disk_.writePage(meta.page, frameData(frame));
    if (!written.ok()) {
        return written;
    }
    meta.dirty = false;
    ++stats_.diskWrites;
    return Status::okStatus();
}

Status BufferPool::logBeforeData(PageId id, ConstPageSpan page) {
    const std::uint64_t lsn = pageLsn(page);
    if (lsn >= log_->nextLsn()) {
        return Status(StatusCode::Corruption, "buffer pool: page " + std::to_string(id) +
                                                  " carries LSN " + std::to_string(lsn) +
                                                  " that the log never issued");
    }
    if (lsn > log_->durableLsn()) {
        return log_->flushTo(lsn);
    }
    return Status::okStatus();
}

void BufferPool::install(FrameId frame, PageId id, bool dirty) {
    FrameMeta& meta = frames_[frame];
    meta.page = id;
    meta.dirty = dirty;
    meta.pins = 0;
    meta.lruPrev = kNoFrame;
    meta.lruNext = kNoFrame;
    meta.inLru = false;
    pageTable_[id] = frame;
    pin(frame);
}

void BufferPool::lruPushBack(FrameId frame) {
    FrameMeta& meta = frames_[frame];
    meta.lruPrev = lruTail_;
    meta.lruNext = kNoFrame;
    if (lruTail_ == kNoFrame) {
        lruHead_ = frame;
    } else {
        frames_[lruTail_].lruNext = frame;
    }
    lruTail_ = frame;
    meta.inLru = true;
}

void BufferPool::lruRemove(FrameId frame) {
    FrameMeta& meta = frames_[frame];
    if (meta.lruPrev == kNoFrame) {
        lruHead_ = meta.lruNext;
    } else {
        frames_[meta.lruPrev].lruNext = meta.lruNext;
    }
    if (meta.lruNext == kNoFrame) {
        lruTail_ = meta.lruPrev;
    } else {
        frames_[meta.lruNext].lruPrev = meta.lruPrev;
    }
    meta.lruPrev = kNoFrame;
    meta.lruNext = kNoFrame;
    meta.inLru = false;
}

void BufferPool::pin(FrameId frame) {
    FrameMeta& meta = frames_[frame];
    if (meta.pins == 0 && meta.inLru) {
        lruRemove(frame);
    }
    ++meta.pins;
}

void BufferPool::unpin(FrameId frame) {
    const std::lock_guard<std::mutex> lock(latch_);
    FrameMeta& meta = frames_[frame];
    --meta.pins;
    if (meta.pins == 0) {
        lruPushBack(frame);
    }
}

void BufferPool::markDirty(FrameId frame) {
    const std::lock_guard<std::mutex> lock(latch_);
    frames_[frame].dirty = true;
}

Status BufferPool::flushPage(PageId id) {
    const std::lock_guard<std::mutex> lock(latch_);
    const auto it = pageTable_.find(id);
    if (it == pageTable_.end() || !frames_[it->second].dirty) {
        return Status::okStatus();
    }
    return writeFrame(it->second);
}

Status BufferPool::flushAll() {
    const std::lock_guard<std::mutex> lock(latch_);
    std::vector<std::pair<PageId, FrameId>> dirty;
    for (const auto& [page, frame] : pageTable_) {
        if (frames_[frame].dirty) {
            dirty.emplace_back(page, frame);
        }
    }
    std::sort(dirty.begin(), dirty.end());
    for (const auto& [page, frame] : dirty) {
        const Status written = writeFrame(frame);
        if (!written.ok()) {
            return written;
        }
    }
    return Status::okStatus();
}

std::size_t BufferPool::residentCount() const {
    const std::lock_guard<std::mutex> lock(latch_);
    return pageTable_.size();
}

bool BufferPool::isResident(PageId id) const {
    const std::lock_guard<std::mutex> lock(latch_);
    return residentFrame(id) != nullptr;
}

bool BufferPool::isDirty(PageId id) const {
    const std::lock_guard<std::mutex> lock(latch_);
    const FrameMeta* meta = residentFrame(id);
    return meta != nullptr && meta->dirty;
}

std::uint32_t BufferPool::pinCount(PageId id) const {
    const std::lock_guard<std::mutex> lock(latch_);
    const FrameMeta* meta = residentFrame(id);
    return meta == nullptr ? 0 : meta->pins;
}

BufferPool::Stats BufferPool::stats() const {
    const std::lock_guard<std::mutex> lock(latch_);
    return stats_;
}

}  // namespace graphstore::storage
