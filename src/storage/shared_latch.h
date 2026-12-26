#ifndef GRAPHSTORE_STORAGE_SHARED_LATCH_H
#define GRAPHSTORE_STORAGE_SHARED_LATCH_H

#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace graphstore::storage {

// A readers-writer latch: many readers or one writer. A writer that is
// waiting blocks new readers, so looping readers never starve a writer on any
// platform; std::shared_mutex leaves that choice to the implementation, and
// glibc's default rwlock prefers readers. Meets the SharedLockable
// requirements, so std::shared_lock and std::unique_lock work with it.
//
// A thread must not take the latch shared twice, or take it in either mode
// while it already holds it: a writer waiting between the two acquires would
// block the second one forever.
//
// Not copyable or movable, because waiting threads point at it.
class SharedLatch {
public:
    SharedLatch() = default;
    SharedLatch(const SharedLatch&) = delete;
    SharedLatch& operator=(const SharedLatch&) = delete;
    SharedLatch(SharedLatch&&) = delete;
    SharedLatch& operator=(SharedLatch&&) = delete;
    ~SharedLatch() = default;

    // post: the calling thread holds the latch alone
    void lock();
    // pre: the calling thread holds the latch alone
    void unlock();
    // post: the calling thread holds the latch shared
    void lock_shared();
    // pre: the calling thread holds the latch shared
    void unlock_shared();

    // post: the number of threads blocked in lock. lock raises it before it
    //       waits, so a value of 1 proves a writer is waiting; tests use it to
    //       order threads, and the latch contract does not depend on it
    std::uint32_t writersWaiting() const;

private:
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::uint32_t readers_ = 0;
    bool writerActive_ = false;
    std::uint32_t writersWaiting_ = 0;
};

}  // namespace graphstore::storage

#endif
