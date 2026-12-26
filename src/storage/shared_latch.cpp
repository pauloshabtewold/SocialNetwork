#include "storage/shared_latch.h"

namespace graphstore::storage {

void SharedLatch::lock() {}

void SharedLatch::unlock() {}

void SharedLatch::lock_shared() {}

void SharedLatch::unlock_shared() {}

std::uint32_t SharedLatch::writersWaiting() const {
    return 0;
}

}  // namespace graphstore::storage
