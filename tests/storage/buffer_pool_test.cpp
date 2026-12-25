#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <string>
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
using graphstore::storage::pageId;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::test::TempDir;

using PageBuffer = std::array<std::byte, kPageSize>;

// Creates path with count pages; page i has a valid header for id i and payload
// bytes [32,4096) drawn from a std::mt19937 seeded with seed. The returned buffers
// hold exactly what writePage was handed.
std::vector<PageBuffer> writePagesFile(const std::string& path, std::size_t count,
                                       std::uint32_t seed) {
    std::vector<PageBuffer> pages;
    auto created = DiskManager::create(path);
    EXPECT_TRUE(created.ok()) << created.status().message();
    if (!created.ok()) {
        return pages;
    }
    DiskManager disk = std::move(created).value();
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> byteDist(0, 255);
    for (std::size_t i = 0; i < count; ++i) {
        const PageId id = disk.allocatePage();
        EXPECT_EQ(id, i);
        PageBuffer page{};
        initPage(PageSpan(page), id, PageType::UserRecords);
        for (std::size_t b = kPageHeaderSize; b < kPageSize; ++b) {
            page[b] = static_cast<std::byte>(byteDist(rng));
        }
        pages.push_back(page);
    }
    for (std::size_t i = 0; i < count; ++i) {
        const Status written = disk.writePage(i, PageSpan(pages[i]));
        EXPECT_TRUE(written.ok()) << written.message();
    }
    const Status synced = disk.sync();
    EXPECT_TRUE(synced.ok()) << synced.message();
    return pages;
}

bool sameBytes(ConstPageSpan actual, const PageBuffer& expected) {
    return std::equal(actual.begin(), actual.end(), expected.begin());
}

// Payload bytes [32,4096) only; the header checksum is restamped on every write.
bool samePayload(ConstPageSpan actual, const PageBuffer& expected) {
    return std::equal(actual.begin() + kPageHeaderSize, actual.end(),
                      expected.begin() + kPageHeaderSize);
}

void fillRange(PageSpan page, std::size_t from, std::size_t to, std::byte value) {
    std::fill(page.begin() + static_cast<std::ptrdiff_t>(from),
              page.begin() + static_cast<std::ptrdiff_t>(to), value);
}

bool rangeHolds(ConstPageSpan page, std::size_t from, std::size_t to, std::byte value) {
    return std::all_of(page.begin() + static_cast<std::ptrdiff_t>(from),
                       page.begin() + static_cast<std::ptrdiff_t>(to),
                       [value](std::byte b) { return b == value; });
}

// M-002-S1-xfkd
TEST(BufferPool, M_002_S1_xfkd_threeMissesThenOneHitWithThreeDiskReads) {
    TempDir dir;
    const std::string path = (dir.path() / "hits.db").string();
    const std::vector<PageBuffer> pages = writePagesFile(path, 4, 1u);
    ASSERT_EQ(pages.size(), 4u);

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, 3 * kPageSize);
    ASSERT_EQ(pool.frameCount(), 3u);

    for (PageId id : {PageId{1}, PageId{2}, PageId{3}, PageId{1}}) {
        auto fetched = pool.fetchPage(id);
        ASSERT_TRUE(fetched.ok()) << "page " << id << ": " << fetched.status().message();
        PageGuard guard = std::move(fetched).value();
        EXPECT_EQ(guard.pageId(), id);
        EXPECT_TRUE(sameBytes(guard.constData(), pages[id])) << "page " << id;
    }

    EXPECT_EQ(pool.stats().misses, 3u);
    EXPECT_EQ(pool.stats().hits, 1u);
    EXPECT_EQ(pool.stats().diskReads, 3u);
    EXPECT_EQ(pool.stats().evictions, 0u);
    EXPECT_EQ(pool.residentCount(), 3u);
}

// M-002-S2-xfkd
TEST(BufferPool, M_002_S2_xfkd_seeded2000StepRunMatchesReferenceAfterFlushAll) {
    TempDir dir;
    const std::string path = (dir.path() / "property.db").string();
    constexpr std::size_t kPages = 20;
    constexpr std::size_t kFrames = 4;
    const std::vector<PageBuffer> pages = writePagesFile(path, kPages, 2u);
    ASSERT_EQ(pages.size(), kPages);

    std::map<PageId, PageBuffer> reference;
    for (PageId id = 0; id < kPages; ++id) {
        reference[id] = pages[id];
    }

    {
        auto opened = DiskManager::openReadWrite(path);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        DiskManager disk = std::move(opened).value();
        BufferPool pool(disk, kFrames * kPageSize);
        ASSERT_EQ(pool.frameCount(), kFrames);

        std::mt19937 rng(20261225u);
        std::uniform_int_distribution<int> opDist(0, 2);
        std::uniform_int_distribution<PageId> pageDist(0, kPages - 1);
        std::uniform_int_distribution<std::size_t> offsetDist(kPageHeaderSize, kPageSize - 8);
        std::uniform_int_distribution<int> byteDist(0, 255);
        std::vector<PageGuard> held;

        for (int step = 0; step < 2000; ++step) {
            const int op = opDist(rng);
            if (op == 0) {
                const PageId id = pageDist(rng);
                std::set<PageId> pinned;
                for (const PageGuard& guard : held) {
                    pinned.insert(guard.pageId());
                }
                auto fetched = pool.fetchPage(id);
                if (pinned.size() == kFrames && pinned.count(id) == 0) {
                    ASSERT_FALSE(fetched.ok()) << "step " << step;
                    ASSERT_EQ(fetched.status().code(), StatusCode::PoolFull) << "step " << step;
                } else {
                    ASSERT_TRUE(fetched.ok())
                        << "step " << step << " page " << id << ": "
                        << fetched.status().message();
                    PageGuard guard = std::move(fetched).value();
                    ASSERT_EQ(guard.pageId(), id);
                    ASSERT_TRUE(samePayload(guard.constData(), reference[id]))
                        << "step " << step << " page " << id;
                    held.push_back(std::move(guard));
                }
            } else if (op == 1 && !held.empty()) {
                std::uniform_int_distribution<std::size_t> pick(0, held.size() - 1);
                PageGuard& guard = held[pick(rng)];
                const std::size_t offset = offsetDist(rng);
                PageBuffer& expected = reference[guard.pageId()];
                PageSpan bytes = guard.data();
                for (std::size_t i = 0; i < 8; ++i) {
                    const auto value = static_cast<std::byte>(byteDist(rng));
                    bytes[offset + i] = value;
                    expected[offset + i] = value;
                }
                guard.markDirty();
            } else if (op == 2 && !held.empty()) {
                std::uniform_int_distribution<std::size_t> pick(0, held.size() - 1);
                const std::size_t index = pick(rng);
                held[index].release();
                held.erase(held.begin() + static_cast<std::ptrdiff_t>(index));
            }
            ASSERT_LE(pool.residentCount(), kFrames) << "step " << step;
        }

        held.clear();
        const Status flushed = pool.flushAll();
        ASSERT_TRUE(flushed.ok()) << flushed.message();
    }

    auto reopened = DiskManager::openReadOnly(path);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    DiskManager fresh = std::move(reopened).value();
    for (PageId id = 0; id < kPages; ++id) {
        PageBuffer out{};
        const Status read = fresh.readPage(id, PageSpan(out));
        ASSERT_TRUE(read.ok()) << "page " << id << ": " << read.message();
        EXPECT_EQ(pageId(out), id);
        EXPECT_TRUE(samePayload(out, reference[id])) << "page " << id << " differs";
    }
}

// M-002-S3-xfkd
TEST(BufferPool, M_002_S3_xfkd_capacityRoundsDownToWholeFramesWithAtLeastOne) {
    TempDir dir;
    const std::string path = (dir.path() / "frames.db").string();
    const std::vector<PageBuffer> pages = writePagesFile(path, 1, 3u);
    ASSERT_EQ(pages.size(), 1u);

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();

    {
        BufferPool pool(disk, 4096 * 3 + 4095);
        EXPECT_EQ(pool.frameCount(), 3u);
    }
    {
        BufferPool pool(disk, 0);
        EXPECT_EQ(pool.frameCount(), 1u);
    }
    {
        BufferPool pool(disk, 100);
        EXPECT_EQ(pool.frameCount(), 1u);
    }
}

// M-002-S4-xfkd
TEST(BufferPool, M_002_S4_xfkd_leastRecentlyUsedPage2IsEvictedForPage3) {
    TempDir dir;
    const std::string path = (dir.path() / "lru.db").string();
    const std::vector<PageBuffer> pages = writePagesFile(path, 4, 4u);
    ASSERT_EQ(pages.size(), 4u);

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, 2 * kPageSize);
    ASSERT_EQ(pool.frameCount(), 2u);

    for (PageId id : {PageId{1}, PageId{2}, PageId{1}}) {
        auto fetched = pool.fetchPage(id);
        ASSERT_TRUE(fetched.ok()) << "page " << id << ": " << fetched.status().message();
    }
    ASSERT_TRUE(pool.isResident(1));
    ASSERT_TRUE(pool.isResident(2));

    {
        auto fetched = pool.fetchPage(3);
        ASSERT_TRUE(fetched.ok()) << fetched.status().message();
        EXPECT_TRUE(sameBytes(fetched.value().constData(), pages[3]));
    }

    EXPECT_FALSE(pool.isResident(2));
    EXPECT_TRUE(pool.isResident(1));
    EXPECT_TRUE(pool.isResident(3));
    EXPECT_EQ(pool.residentCount(), 2u);
    EXPECT_EQ(pool.stats().evictions, 1u);
}

// M-002-S5-xfkd
TEST(BufferPool, M_002_S5_xfkd_dirtyVictimIsWrittenBeforeItsFrameIsReused) {
    TempDir dir;
    const std::string path = (dir.path() / "writeback.db").string();
    const std::vector<PageBuffer> pages = writePagesFile(path, 4, 5u);
    ASSERT_EQ(pages.size(), 4u);

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, 2 * kPageSize);
    ASSERT_EQ(pool.frameCount(), 2u);

    {
        auto fetched = pool.fetchPage(1);
        ASSERT_TRUE(fetched.ok()) << fetched.status().message();
        PageGuard guard = std::move(fetched).value();
        fillRange(guard.data(), 500, 700, std::byte{0xC3});
        guard.markDirty();
    }
    ASSERT_TRUE(pool.isDirty(1));
    EXPECT_EQ(pool.pinCount(1), 0u);

    for (PageId id : {PageId{2}, PageId{3}}) {
        auto fetched = pool.fetchPage(id);
        ASSERT_TRUE(fetched.ok()) << "page " << id << ": " << fetched.status().message();
    }
    EXPECT_FALSE(pool.isResident(1));
    EXPECT_EQ(pool.stats().diskWrites, 1u);
    EXPECT_EQ(pool.stats().evictions, 1u);

    {
        auto reader = DiskManager::openReadOnly(path);
        ASSERT_TRUE(reader.ok()) << reader.status().message();
        DiskManager onDisk = std::move(reader).value();
        PageBuffer out{};
        const Status read = onDisk.readPage(1, PageSpan(out));
        ASSERT_TRUE(read.ok()) << read.message();
        EXPECT_TRUE(rangeHolds(out, 500, 700, std::byte{0xC3}))
            << "page 1 was not written to disk before its frame was reused";
    }

    auto refetched = pool.fetchPage(1);
    ASSERT_TRUE(refetched.ok()) << refetched.status().message();
    const PageGuard& guard = refetched.value();
    EXPECT_TRUE(rangeHolds(guard.constData(), 500, 700, std::byte{0xC3}));
    EXPECT_TRUE(std::equal(guard.constData().begin() + 700, guard.constData().end(),
                           pages[1].begin() + 700));
    EXPECT_TRUE(std::equal(guard.constData().begin() + kPageHeaderSize,
                           guard.constData().begin() + 500,
                           pages[1].begin() + kPageHeaderSize));
}

// M-002-S6-xfkd
TEST(BufferPool, M_002_S6_xfkd_allFramesPinnedIsPoolFullAndPinnedFramesUnchanged) {
    TempDir dir;
    const std::string path = (dir.path() / "full.db").string();
    const std::vector<PageBuffer> pages = writePagesFile(path, 4, 6u);
    ASSERT_EQ(pages.size(), 4u);

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, 2 * kPageSize);
    ASSERT_EQ(pool.frameCount(), 2u);

    auto first = pool.fetchPage(1);
    ASSERT_TRUE(first.ok()) << first.status().message();
    auto second = pool.fetchPage(2);
    ASSERT_TRUE(second.ok()) << second.status().message();

    auto third = pool.fetchPage(3);
    ASSERT_FALSE(third.ok());
    EXPECT_EQ(third.status().code(), StatusCode::PoolFull);
    EXPECT_EQ(third.status().message(), "buffer pool: all 2 frames are pinned");

    EXPECT_FALSE(pool.isResident(3));
    EXPECT_TRUE(pool.isResident(1));
    EXPECT_TRUE(pool.isResident(2));
    EXPECT_EQ(pool.pinCount(1), 1u);
    EXPECT_EQ(pool.pinCount(2), 1u);
    EXPECT_EQ(pool.stats().evictions, 0u);
    EXPECT_TRUE(sameBytes(first.value().constData(), pages[1]));
    EXPECT_TRUE(sameBytes(second.value().constData(), pages[2]));

    auto again = pool.fetchPage(1);
    ASSERT_TRUE(again.ok()) << again.status().message();
    EXPECT_TRUE(sameBytes(again.value().constData(), pages[1]));
    EXPECT_EQ(pool.pinCount(1), 2u);
}

// M-002-S7-xfkd
TEST(BufferPool, M_002_S7_xfkd_corruptPageIsRefusedAndOccupiesNoFrame) {
    TempDir dir;
    const std::string path = (dir.path() / "corrupt.db").string();
    const std::vector<PageBuffer> pages = writePagesFile(path, 4, 7u);
    ASSERT_EQ(pages.size(), 4u);

    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        ASSERT_TRUE(file);
        const std::streamoff offset = 2 * static_cast<std::streamoff>(kPageSize) + 1000;
        file.seekg(offset);
        char byte = 0;
        file.read(&byte, 1);
        byte = static_cast<char>(byte ^ 0x04);
        file.seekp(offset);
        file.write(&byte, 1);
        ASSERT_TRUE(file);
    }

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, kPageSize);
    ASSERT_EQ(pool.frameCount(), 1u);

    auto damaged = pool.fetchPage(2);
    ASSERT_FALSE(damaged.ok());
    EXPECT_EQ(damaged.status().code(), StatusCode::Corruption);
    EXPECT_FALSE(pool.isResident(2));
    EXPECT_EQ(pool.residentCount(), 0u);
    EXPECT_EQ(pool.pinCount(2), 0u);

    auto good = pool.fetchPage(1);
    ASSERT_TRUE(good.ok()) << good.status().message();
    EXPECT_TRUE(sameBytes(good.value().constData(), pages[1]));
    EXPECT_TRUE(pool.isResident(1));
    EXPECT_EQ(pool.residentCount(), 1u);
}

TEST(BufferPool, movedFromGuardReleasesNothing) {
    TempDir dir;
    const std::string path = (dir.path() / "move.db").string();
    const std::vector<PageBuffer> pages = writePagesFile(path, 2, 9u);
    ASSERT_EQ(pages.size(), 2u);

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, 2 * kPageSize);

    auto a = pool.fetchPage(1);
    ASSERT_TRUE(a.ok()) << a.status().message();
    auto b = pool.fetchPage(1);
    ASSERT_TRUE(b.ok()) << b.status().message();
    PageGuard kept = std::move(a).value();
    ASSERT_EQ(pool.pinCount(1), 2u);

    {
        PageGuard source = std::move(b).value();
        PageGuard target = std::move(source);
        EXPECT_EQ(target.pageId(), 1u);
        EXPECT_EQ(pool.pinCount(1), 2u);
    }
    EXPECT_EQ(pool.pinCount(1), 1u);

    kept.release();
    EXPECT_EQ(pool.pinCount(1), 0u);
    EXPECT_TRUE(pool.isResident(1));
}

// M-002-S8-xfkd
TEST(BufferPool, M_002_S8_xfkd_failedVictimWriteKeepsPageResidentAndDirty) {
    TempDir dir;
    const std::string path = (dir.path() / "readonly.db").string();
    const std::vector<PageBuffer> pages = writePagesFile(path, 4, 8u);
    ASSERT_EQ(pages.size(), 4u);

    // pwrite on an O_RDONLY descriptor fails with EBADF, so every write fails.
    auto opened = DiskManager::openReadOnly(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    BufferPool pool(disk, kPageSize);
    ASSERT_EQ(pool.frameCount(), 1u);

    {
        auto fetched = pool.fetchPage(1);
        ASSERT_TRUE(fetched.ok()) << fetched.status().message();
        PageGuard guard = std::move(fetched).value();
        fillRange(guard.data(), 100, 200, std::byte{0x5A});
        guard.markDirty();
        guard.release();
    }
    ASSERT_TRUE(pool.isDirty(1));

    auto evicting = pool.fetchPage(2);
    ASSERT_FALSE(evicting.ok());
    EXPECT_EQ(evicting.status().code(), StatusCode::IoError);
    EXPECT_TRUE(pool.isResident(1));
    EXPECT_TRUE(pool.isDirty(1));
    EXPECT_FALSE(pool.isResident(2));

    {
        auto refetched = pool.fetchPage(1);
        ASSERT_TRUE(refetched.ok()) << refetched.status().message();
        EXPECT_TRUE(rangeHolds(refetched.value().constData(), 100, 200, std::byte{0x5A}))
            << "page 1 lost its modified bytes";
    }
    EXPECT_EQ(pool.pinCount(1), 0u);

    const Status flushed = pool.flushAll();
    EXPECT_EQ(flushed.code(), StatusCode::IoError);
    EXPECT_TRUE(pool.isDirty(1));
    EXPECT_TRUE(pool.isResident(1));
}

}  // namespace
