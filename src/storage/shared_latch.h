#ifndef GRAPHSTORE_STORAGE_SHARED_LATCH_H
#define GRAPHSTORE_STORAGE_SHARED_LATCH_H

#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace graphstore::storage {

class SharedLatch {
public:
    SharedLatch() = default;
    SharedLatch(const SharedLatch&) = delete;
    SharedLatch& operator=(const SharedLatch&) = delete;
    SharedLatch(SharedLatch&&) = delete;
    SharedLatch& operator=(SharedLatch&&) = delete;
    ~SharedLatch() = default;

    void lock();
    void unlock();
    void lock_shared();
    void unlock_shared();

    std::uint32_t writersWaiting() const;

private:
    mutable std::mutex mutex_;
    std::condition_variable changed_;
};

}  // namespace graphstore::storage

#endif
