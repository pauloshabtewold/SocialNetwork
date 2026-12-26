#include "storage/shared_latch.h"

#include <condition_variable>
#include <cstdint>
#include <mutex>

// Every wait uses the predicate form, so a spurious wakeup only re-checks the
// condition.

namespace graphstore::storage {

void SharedLatch::lock() {
    std::unique_lock<std::mutex> guard(mutex_);
    ++writersWaiting_;
    changed_.wait(guard, [this] { return !writerActive_ && readers_ == 0; });
    --writersWaiting_;
    writerActive_ = true;
}

void SharedLatch::unlock() {
    {
        const std::lock_guard<std::mutex> guard(mutex_);
        writerActive_ = false;
    }
    changed_.notify_all();
}

void SharedLatch::lock_shared() {
    std::unique_lock<std::mutex> guard(mutex_);
    changed_.wait(guard, [this] { return !writerActive_ && writersWaiting_ == 0; });
    ++readers_;
}

void SharedLatch::unlock_shared() {
    bool last = false;
    {
        const std::lock_guard<std::mutex> guard(mutex_);
        --readers_;
        last = readers_ == 0;
    }
    // One condition variable serves readers and writers, so notify_all: a
    // single wakeup could land on a thread whose predicate is still false.
    if (last) {
        changed_.notify_all();
    }
}

std::uint32_t SharedLatch::writersWaiting() const {
    const std::lock_guard<std::mutex> guard(mutex_);
    return writersWaiting_;
}

}  // namespace graphstore::storage
