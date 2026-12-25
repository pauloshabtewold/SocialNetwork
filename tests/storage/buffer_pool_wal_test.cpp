#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "storage/buffer_pool.h"
#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::BufferPool;
using graphstore::storage::DiskManager;
using graphstore::storage::kPageSize;
using graphstore::storage::Lsn;
using graphstore::storage::PageImage;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::pageLsn;
using graphstore::storage::sealChecksum;
using graphstore::storage::setPageLsn;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::WriteAheadLog;
using graphstore::test::TempDir;

using PageBuffer = std::array<std::byte, kPageSize>;

DiskManager createDisk(const std::string& path) {
    auto created = DiskManager::create(path);
    EXPECT_TRUE(created.ok()) << created.status().message();
    return std::move(created).value();
}

TEST(LogBeforeData, M_001_S13_rzxd_evictingPageAboveDurableLsnFlushesTheLogFirst) {
    TempDir dir;
    const std::string dataPath = (dir.path() / "store.gsdb").string();
    const std::string logPath = dataPath + ".wal";
    DiskManager disk = createDisk(dataPath);
    const Status fresh = WriteAheadLog::writeFresh(logPath, 1);
    ASSERT_TRUE(fresh.ok()) << fresh.message();
    auto opened = WriteAheadLog::open(logPath);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    WriteAheadLog log = std::move(opened).value();

    BufferPool pool(disk, kPageSize);
    ASSERT_EQ(pool.frameCount(), 1u);
    pool.attachLog(log);

    auto first = pool.newPage(PageType::UserRecords);
    ASSERT_TRUE(first.ok()) << first.status().message();
    auto guard = std::move(first).value();
    const auto id = guard.pageId();
    guard.data()[100] = std::byte{0x5c};

    PageImage image{id, {}};
    for (std::size_t i = 0; i < kPageSize; ++i) {
        image.bytes[i] = guard.data()[i];
    }
    const Lsn issued = log.nextLsn();
    setPageLsn(PageSpan(image.bytes), issued);
    sealChecksum(PageSpan(image.bytes));
    const std::vector<PageImage> images{image};
    auto appended = log.append(images);
    ASSERT_TRUE(appended.ok()) << appended.status().message();
    ASSERT_EQ(appended.value(), issued);
    ASSERT_LT(log.durableLsn(), issued);

    setPageLsn(guard.data(), issued);
    guard.markDirty();
    guard.release();

    // The only frame holds the dirty page, so the next page evicts it.
    auto second = pool.newPage(PageType::UserRecords);
    ASSERT_TRUE(second.ok()) << second.status().message();
    EXPECT_EQ(pool.stats().evictions, 1u);
    EXPECT_FALSE(pool.isResident(id));
    EXPECT_GE(log.durableLsn(), issued);

    PageBuffer onDisk{};
    const Status read = disk.readPage(id, PageSpan(onDisk));
    ASSERT_TRUE(read.ok()) << read.message();
    EXPECT_EQ(pageLsn(onDisk), issued);
    EXPECT_EQ(onDisk[100], std::byte{0x5c});
}

TEST(LogBeforeData, M_001_S14_rzxd_pageWithUnissuedLsnIsNotWrittenAndStaysDirty) {
    TempDir dir;
    const std::string dataPath = (dir.path() / "store.gsdb").string();
    const std::string logPath = dataPath + ".wal";
    DiskManager disk = createDisk(dataPath);
    const Status fresh = WriteAheadLog::writeFresh(logPath, 1);
    ASSERT_TRUE(fresh.ok()) << fresh.message();
    auto opened = WriteAheadLog::open(logPath);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    WriteAheadLog log = std::move(opened).value();

    BufferPool pool(disk, 4 * kPageSize);
    pool.attachLog(log);
    std::vector<std::uint64_t> ids;
    for (int i = 0; i < 3; ++i) {
        auto page = pool.newPage(PageType::UserRecords);
        ASSERT_TRUE(page.ok()) << page.status().message();
        ids.push_back(page.value().pageId());
        if (i == 2) {
            setPageLsn(page.value().data(), log.nextLsn() + 5);
        }
    }
    ASSERT_EQ(ids[2], 2u);

    const Status flushed = pool.flushAll();
    EXPECT_EQ(flushed.code(), StatusCode::Corruption);
    EXPECT_NE(flushed.message().find("page 2"), std::string::npos) << flushed.message();
    EXPECT_TRUE(pool.isDirty(2));

    PageBuffer onDisk{};
    const Status read = disk.readPage(2, PageSpan(onDisk));
    EXPECT_FALSE(read.ok()) << "page 2 reached the data file";
}

// Keep: the locked buffer pool, user store and security hardening tests cover
// the rest of milestone 2; this pins that a pool with no log attached still
// writes a page carrying LSN 0.
TEST(LogBeforeData, M_001_S15_rzxd_poolWithoutLogWritesLsnZeroPagesAsBefore) {
    TempDir dir;
    const std::string dataPath = (dir.path() / "store.gsdb").string();
    DiskManager disk = createDisk(dataPath);
    BufferPool pool(disk, kPageSize);

    auto page = pool.newPage(PageType::FriendRecords);
    ASSERT_TRUE(page.ok()) << page.status().message();
    const auto id = page.value().pageId();
    page.value().data()[200] = std::byte{0x7e};
    page.value().release();

    const Status flushed = pool.flushAll();
    ASSERT_TRUE(flushed.ok()) << flushed.message();
    EXPECT_FALSE(pool.isDirty(id));

    PageBuffer onDisk{};
    const Status read = disk.readPage(id, PageSpan(onDisk));
    ASSERT_TRUE(read.ok()) << read.message();
    EXPECT_EQ(pageLsn(onDisk), 0u);
    EXPECT_EQ(onDisk[200], std::byte{0x7e});
}

}  // namespace
