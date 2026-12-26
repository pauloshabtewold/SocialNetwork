#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <future>
#include <latch>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "storage/buffer_pool.h"
#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/status.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::BufferPool;
using graphstore::storage::ConstPageSpan;
using graphstore::storage::DiskManager;
using graphstore::storage::initPage;
using graphstore::storage::kPageHeaderSize;
using graphstore::storage::kPageSize;
using graphstore::storage::PageGuard;
using graphstore::storage::PageId;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::test::TempDir;
using Clock = std::chrono::steady_clock;

using PageBuffer = std::array<std::byte, kPageSize>;

constexpr auto kDeadline = std::chrono::seconds(10);

// Payload byte b of page id is (id + b) mod 256, so for fewer than 256 pages
// every page's payload is distinct and names its id.
std::byte payloadByte(PageId id, std::size_t b) {
    return static_cast<std::byte>((id + b) & 0xFF);
}

bool holdsPayloadOf(ConstPageSpan page, PageId id) {
    for (std::size_t b = kPageHeaderSize; b < kPageSize; ++b) {
        if (page[b] != payloadByte(id, b)) {
            return false;
        }
    }
    return true;
}

// Creates path with count sealed pages whose payload encodes their id.
void writeIdPagesFile(const std::string& path, std::size_t count) {
    auto created = DiskManager::create(path);
    ASSERT_TRUE(created.ok()) << created.status().message();
    DiskManager disk = std::move(created).value();
    for (std::size_t i = 0; i < count; ++i) {
        const PageId id = disk.allocatePage();
        ASSERT_EQ(id, i);
        PageBuffer page{};
        initPage(PageSpan(page), id, PageType::UserRecords);
        for (std::size_t b = kPageHeaderSize; b < kPageSize; ++b) {
            page[b] = payloadByte(id, b);
        }
        const Status written = disk.writePage(id, PageSpan(page));
        ASSERT_TRUE(written.ok()) << written.message();
    }
    const Status synced = disk.sync();
    ASSERT_TRUE(synced.ok()) << synced.message();
}

void flipByte(const std::string& path, PageId id, std::size_t offsetInPage) {
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    ASSERT_TRUE(file);
    const std::streamoff offset =
        static_cast<std::streamoff>(id) * static_cast<std::streamoff>(kPageSize) +
        static_cast<std::streamoff>(offsetInPage);
    file.seekg(offset);
    char byte = 0;
    file.read(&byte, 1);
    byte = static_cast<char>(byte ^ 0x04);
    file.seekp(offset);
    file.write(&byte, 1);
    ASSERT_TRUE(file);
}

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

// M-001-S2-dsru
TEST(BufferPoolConcurrency, M_001_S2_dsru_eightThreadsSeededFetchesSeeOwnPagesAndCountsAddUp) {
    TempDir dir;
    const std::string path = (dir.path() / "seeded.db").string();
    constexpr std::size_t kPages = 200;
    constexpr int kThreads = 8;
    constexpr int kFetchesPerThread = 4000;
    writeIdPagesFile(path, kPages);
    ASSERT_FALSE(HasFatalFailure());

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, 16 * kPageSize);
    ASSERT_EQ(pool.frameCount(), 16u);

    std::atomic<int> failedFetches{0};
    std::atomic<int> wrongPages{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            std::mt19937 rng(20261225u + static_cast<std::uint32_t>(t));
            std::uniform_int_distribution<PageId> pageDist(0, kPages - 1);
            for (int i = 0; i < kFetchesPerThread; ++i) {
                const PageId id = pageDist(rng);
                auto fetched = pool.fetchPage(id);
                if (!fetched.ok()) {
                    failedFetches.fetch_add(1);
                    continue;
                }
                PageGuard guard = std::move(fetched).value();
                if (guard.pageId() != id || !holdsPayloadOf(guard.constData(), id)) {
                    wrongPages.fetch_add(1);
                }
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }

    EXPECT_EQ(failedFetches.load(), 0);
    EXPECT_EQ(wrongPages.load(), 0);
    const BufferPool::Stats stats = pool.stats();
    EXPECT_EQ(stats.hits + stats.misses, 32000u);
    for (PageId id = 0; id < kPages; ++id) {
        EXPECT_EQ(pool.pinCount(id), 0u) << "page " << id;
    }
}

// M-001-S7-dsru
TEST(BufferPoolConcurrency, M_001_S7_dsru_eightThreadsFetchingOneColdPageReadItOnce) {
    TempDir dir;
    const std::string path = (dir.path() / "cold.db").string();
    writeIdPagesFile(path, 8);
    ASSERT_FALSE(HasFatalFailure());

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, 16 * kPageSize);
    ASSERT_FALSE(pool.isResident(5));

    constexpr int kThreads = 8;
    std::latch start(kThreads);
    std::vector<PageBuffer> seen(kThreads);
    std::vector<int> ok(kThreads, 0);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            start.arrive_and_wait();
            auto fetched = pool.fetchPage(5);
            if (!fetched.ok()) {
                return;
            }
            PageGuard guard = std::move(fetched).value();
            ConstPageSpan bytes = guard.constData();
            std::copy(bytes.begin(), bytes.end(), seen[static_cast<std::size_t>(t)].begin());
            ok[static_cast<std::size_t>(t)] = guard.pageId() == 5 ? 1 : 0;
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }

    for (int t = 0; t < kThreads; ++t) {
        const auto index = static_cast<std::size_t>(t);
        EXPECT_EQ(ok[index], 1) << "thread " << t;
        EXPECT_TRUE(holdsPayloadOf(ConstPageSpan(seen[index]), 5)) << "thread " << t;
        EXPECT_TRUE(seen[index] == seen[0]) << "thread " << t << " saw other bytes";
    }
    const BufferPool::Stats stats = pool.stats();
    EXPECT_EQ(stats.diskReads, 1u);
    EXPECT_EQ(stats.misses, 1u);
    EXPECT_EQ(stats.hits, 7u);
    EXPECT_EQ(pool.pinCount(5), 0u);
}

// M-001-S10-dsru
TEST(BufferPoolConcurrency, M_001_S10_dsru_fifthFetchOnFullyPinnedPoolIsPoolFullThenSucceeds) {
    TempDir dir;
    const std::string path = (dir.path() / "full.db").string();
    writeIdPagesFile(path, 8);
    ASSERT_FALSE(HasFatalFailure());

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, 4 * kPageSize);
    ASSERT_EQ(pool.frameCount(), 4u);

    constexpr int kHolders = 4;
    const Clock::time_point deadline = Clock::now() + kDeadline;
    std::atomic<int> holding{0};
    std::atomic<int> fetchFailures{0};
    std::vector<std::atomic<bool>> releaseHolder(kHolders);
    std::vector<std::atomic<bool>> released(kHolders);
    for (int h = 0; h < kHolders; ++h) {
        releaseHolder[static_cast<std::size_t>(h)].store(false);
        released[static_cast<std::size_t>(h)].store(false);
    }
    std::vector<std::thread> holders;
    for (int h = 0; h < kHolders; ++h) {
        holders.emplace_back([&, h] {
            const auto index = static_cast<std::size_t>(h);
            auto fetched = pool.fetchPage(static_cast<PageId>(h));
            if (!fetched.ok()) {
                fetchFailures.fetch_add(1);
                released[index].store(true);
                return;
            }
            PageGuard guard = std::move(fetched).value();
            holding.fetch_add(1);
            waitUntil(deadline, [&] { return releaseHolder[index].load(); });
            guard.release();
            released[index].store(true);
        });
    }
    auto releaseAll = [&] {
        for (int h = 0; h < kHolders; ++h) {
            releaseHolder[static_cast<std::size_t>(h)].store(true);
        }
        for (std::thread& t : holders) {
            t.join();
        }
    };

    if (!waitUntil(deadline, [&] { return holding.load() == kHolders; })) {
        ADD_FAILURE() << "only " << holding.load() << " of 4 holders pinned a frame ("
                      << fetchFailures.load() << " fetches failed)";
        releaseAll();
        return;
    }

    auto fifth = std::async(std::launch::async, [&] { return pool.fetchPage(4); });
    if (fifth.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
        ADD_FAILURE() << "fetchPage blocked on a pool whose 4 frames are all pinned";
        releaseAll();
        fifth.wait();
        return;
    }
    auto full = fifth.get();
    EXPECT_FALSE(full.ok());
    EXPECT_EQ(full.status().code(), StatusCode::PoolFull);
    EXPECT_EQ(full.status().message(), "buffer pool: all 4 frames are pinned");
    EXPECT_FALSE(pool.isResident(4));

    releaseHolder[0].store(true);
    EXPECT_TRUE(waitUntil(deadline, [&] { return released[0].load(); }));
    auto again = pool.fetchPage(4);
    ASSERT_TRUE(again.ok()) << again.status().message();
    EXPECT_EQ(again.value().pageId(), 4u);
    EXPECT_TRUE(holdsPayloadOf(again.value().constData(), 4));
    again.value().release();

    releaseAll();
}

// M-001-S11-dsru
TEST(BufferPoolConcurrency, M_001_S11_dsru_corruptPageFetchedByFourThreadsIsCorruptionForEach) {
    TempDir dir;
    const std::string path = (dir.path() / "corrupt.db").string();
    writeIdPagesFile(path, 8);
    ASSERT_FALSE(HasFatalFailure());
    flipByte(path, 7, 1000);
    ASSERT_FALSE(HasFatalFailure());

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, 4 * kPageSize);
    ASSERT_EQ(pool.frameCount(), 4u);

    for (PageId id : {PageId{0}, PageId{1}}) {
        auto warm = pool.fetchPage(id);
        ASSERT_TRUE(warm.ok()) << warm.status().message();
    }
    ASSERT_EQ(pool.residentCount(), 2u);

    constexpr int kThreads = 4;
    std::latch start(kThreads);
    std::vector<StatusCode> codes(kThreads, StatusCode::Ok);
    std::vector<std::string> messages(kThreads);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            start.arrive_and_wait();
            auto fetched = pool.fetchPage(7);
            const auto index = static_cast<std::size_t>(t);
            if (fetched.ok()) {
                codes[index] = StatusCode::Ok;
                return;
            }
            codes[index] = fetched.status().code();
            messages[index] = fetched.status().message();
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }

    for (int t = 0; t < kThreads; ++t) {
        const auto index = static_cast<std::size_t>(t);
        EXPECT_EQ(codes[index], StatusCode::Corruption) << "thread " << t;
        EXPECT_EQ(messages[index], path + ": page 7: checksum mismatch") << "thread " << t;
    }
    EXPECT_FALSE(pool.isResident(7));
    EXPECT_EQ(pool.residentCount(), 2u);
    EXPECT_EQ(pool.pinCount(7), 0u);

    // Every frame is free to pin: 4 distinct pages fit in the 4-frame pool.
    std::vector<PageGuard> all;
    for (PageId id : {PageId{0}, PageId{1}, PageId{2}, PageId{3}}) {
        auto fetched = pool.fetchPage(id);
        ASSERT_TRUE(fetched.ok()) << "page " << id << ": " << fetched.status().message();
        all.push_back(std::move(fetched).value());
    }
}

}  // namespace
