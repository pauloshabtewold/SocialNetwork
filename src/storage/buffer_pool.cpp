#include "storage/buffer_pool.h"

#include <algorithm>
#include <string>
#include <utility>

#include "storage/wal.h"

// A resident page is in exactly one of two states: pinned (pins > 0, not in
// lru_) or unpinned (in lru_). pin and unpin move it between them.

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
    if (const auto it = pageTable_.find(id); it != pageTable_.end()) {
        ++stats_.hits;
        pin(it->second);
        return PageGuard(this, it->second, id);
    }
    ++stats_.misses;
    Result<FrameId> claimed = claimFrame();
    if (!claimed.ok()) {
        return claimed.status();
    }
    const FrameId frame = claimed.value();
    ++stats_.diskReads;
    const Status read = disk_.readPage(id, frameData(frame));
    if (!read.ok()) {
        freeFrames_.push_back(frame);
        return read;
    }
    return install(frame, id, false);
}

Result<PageGuard> BufferPool::newPage(PageType type) {
    // The frame is claimed before the id so a PoolFull leaves the file's page
    // count unchanged.
    Result<FrameId> claimed = claimFrame();
    if (!claimed.ok()) {
        return claimed.status();
    }
    const FrameId frame = claimed.value();
    const PageId id = disk_.allocatePage();
    initPage(frameData(frame), id, type);
    return install(frame, id, true);
}

Result<BufferPool::FrameId> BufferPool::claimFrame() {
    if (!freeFrames_.empty()) {
        const FrameId frame = freeFrames_.back();
        freeFrames_.pop_back();
        return frame;
    }
    if (lru_.empty()) {
        return Status(StatusCode::PoolFull,
                      "buffer pool: all " + std::to_string(frames_.size()) + " frames are pinned");
    }
    const FrameId victim = lru_.front();
    FrameMeta& meta = frames_[victim];
    if (meta.dirty) {
        // On a failed write the victim keeps its frame, its bytes and its
        // dirty flag, so no modification is lost.
        const Status written = writeFrame(victim);
        if (!written.ok()) {
            return written;
        }
    }
    lru_.pop_front();
    meta.inLru = false;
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

PageGuard BufferPool::install(FrameId frame, PageId id, bool dirty) {
    FrameMeta& meta = frames_[frame];
    meta.page = id;
    meta.dirty = dirty;
    meta.pins = 0;
    meta.inLru = false;
    pageTable_[id] = frame;
    pin(frame);
    return PageGuard(this, frame, id);
}

void BufferPool::pin(FrameId frame) {
    FrameMeta& meta = frames_[frame];
    if (meta.pins == 0 && meta.inLru) {
        lru_.erase(meta.lruPos);
        meta.inLru = false;
    }
    ++meta.pins;
}

void BufferPool::unpin(FrameId frame) {
    FrameMeta& meta = frames_[frame];
    --meta.pins;
    if (meta.pins == 0) {
        meta.lruPos = lru_.insert(lru_.end(), frame);
        meta.inLru = true;
    }
}

void BufferPool::markDirty(FrameId frame) {
    frames_[frame].dirty = true;
}

Status BufferPool::flushPage(PageId id) {
    const auto it = pageTable_.find(id);
    if (it == pageTable_.end() || !frames_[it->second].dirty) {
        return Status::okStatus();
    }
    return writeFrame(it->second);
}

Status BufferPool::flushAll() {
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
    return pageTable_.size();
}

bool BufferPool::isResident(PageId id) const {
    return residentFrame(id) != nullptr;
}

bool BufferPool::isDirty(PageId id) const {
    const FrameMeta* meta = residentFrame(id);
    return meta != nullptr && meta->dirty;
}

std::uint32_t BufferPool::pinCount(PageId id) const {
    const FrameMeta* meta = residentFrame(id);
    return meta == nullptr ? 0 : meta->pins;
}

const BufferPool::Stats& BufferPool::stats() const {
    return stats_;
}

}  // namespace graphstore::storage
