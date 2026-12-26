#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include "storage/shared_latch.h"

namespace {

using graphstore::storage::SharedLatch;
using Clock = std::chrono::steady_clock;

constexpr auto kDeadline = std::chrono::seconds(10);
constexpr auto kBrokenLatchWindow = std::chrono::milliseconds(200);

// Spins until done() holds or deadline passes; returns done() at the end.
template <typename Done>
bool waitUntil(Clock::time_point deadline, Done done) {
    while (!done()) {
        if (Clock::now() >= deadline) {
            return done();
        }
        std::this_thread::yield();
    }
    return true;
}

// M-001-S1-dsru
TEST(SharedLatch, M_001_S1_dsru_eightReadersShareAndWriterWaitsForAllReleases) {
    constexpr int kReaders = 8;
    SharedLatch latch;
    std::barrier meet(kReaders);
    std::atomic<int> inside{0};
    std::atomic<int> metAtBarrier{0};
    std::atomic<int> sawAllInside{0};
    std::atomic<bool> release{false};
    const Clock::time_point deadline = Clock::now() + kDeadline;

    std::vector<std::thread> readers;
    for (int r = 0; r < kReaders; ++r) {
        readers.emplace_back([&] {
            latch.lock_shared();
            inside.fetch_add(1);
            // A latch that never lets 8 readers in together times out here
            // instead of hanging at the barrier.
            if (waitUntil(deadline, [&] { return inside.load() == kReaders; })) {
                sawAllInside.fetch_add(1);
                meet.arrive_and_wait();
                metAtBarrier.fetch_add(1);
                waitUntil(deadline, [&] { return release.load(); });
            }
            inside.fetch_sub(1);
            latch.unlock_shared();
        });
    }

    const bool allMet =
        waitUntil(deadline, [&] { return metAtBarrier.load() == kReaders; });
    EXPECT_TRUE(allMet) << "only " << metAtBarrier.load()
                        << " of 8 readers held the latch shared at the same time";

    std::atomic<bool> writerLocked{false};
    std::atomic<int> insideWhenWriterLocked{-1};
    std::thread writer([&] {
        latch.lock();
        insideWhenWriterLocked.store(inside.load());
        writerLocked.store(true);
        latch.unlock();
    });

    const Clock::time_point window = Clock::now() + kBrokenLatchWindow;
    waitUntil(window, [&] { return writerLocked.load(); });
    EXPECT_FALSE(writerLocked.load()) << "lock() returned while 8 readers held the latch";

    release.store(true);
    for (std::thread& t : readers) {
        t.join();
    }
    writer.join();

    EXPECT_EQ(sawAllInside.load(), kReaders);
    EXPECT_TRUE(writerLocked.load());
    EXPECT_EQ(insideWhenWriterLocked.load(), 0)
        << "lock() returned with readers still inside the shared section";
}

// M-001-S6-dsru
TEST(SharedLatch, M_001_S6_dsru_waitingWriterBlocksNewReaderUntilItHasRun) {
    SharedLatch latch;
    std::atomic<int> readersIn{0};
    std::atomic<bool> releaseReaders{false};
    std::atomic<bool> writerRan{false};
    std::atomic<bool> sawWriter{false};
    std::atomic<bool> thirdEntered{false};
    const Clock::time_point deadline = Clock::now() + kDeadline;

    std::vector<std::thread> readers;
    for (int r = 0; r < 2; ++r) {
        readers.emplace_back([&] {
            latch.lock_shared();
            readersIn.fetch_add(1);
            waitUntil(deadline, [&] { return releaseReaders.load(); });
            latch.unlock_shared();
        });
    }
    ASSERT_TRUE(waitUntil(deadline, [&] { return readersIn.load() == 2; }))
        << "2 readers did not both take the latch shared";

    std::thread writer([&] {
        latch.lock();
        writerRan.store(true);
        latch.unlock();
    });

    const bool writerWaiting =
        waitUntil(deadline, [&] { return latch.writersWaiting() == 1; });
    EXPECT_TRUE(writerWaiting) << "writersWaiting() did not report 1 within 10 s (last value "
                               << latch.writersWaiting() << ")";

    std::thread third;
    if (writerWaiting) {
        third = std::thread([&] {
            latch.lock_shared();
            sawWriter.store(writerRan.load());
            thirdEntered.store(true);
            latch.unlock_shared();
        });
        const Clock::time_point window = Clock::now() + kBrokenLatchWindow;
        waitUntil(window, [&] { return thirdEntered.load(); });
        EXPECT_FALSE(thirdEntered.load())
            << "a new reader took the latch while a writer was waiting";
    }

    releaseReaders.store(true);
    for (std::thread& t : readers) {
        t.join();
    }
    writer.join();
    if (third.joinable()) {
        third.join();
        EXPECT_TRUE(thirdEntered.load());
        EXPECT_TRUE(sawWriter.load())
            << "the third reader entered before the waiting writer had run";
    }
    EXPECT_TRUE(writerRan.load());
}

}  // namespace
