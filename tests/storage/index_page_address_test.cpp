#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/status.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"

namespace {

using graphstore::storage::DiskManager;
using graphstore::storage::getU64;
using graphstore::storage::initPage;
using graphstore::storage::kIndexPageFlag;
using graphstore::storage::kPageSize;
using graphstore::storage::PageId;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::sealChecksum;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::test::TempDir;
using graphstore::test::durable::Bytes;
using graphstore::test::durable::readBytes;
using graphstore::test::durable::writeBytes;

using PageBuffer = std::array<std::byte, kPageSize>;

PageBuffer pageWith(PageId id, PageType type, std::byte payload) {
    PageBuffer page{};
    initPage(PageSpan(page), id, type);
    page[200] = payload;
    return page;
}

bool allZero(const PageBuffer& page) {
    return std::all_of(page.begin(), page.end(), [](std::byte b) { return b == std::byte{0}; });
}

// M-001-S6-jjoa
TEST(IndexPageAddress, M_001_S6_jjoa_bplx_flaggedFirstIdMapsPageNToOffsetN) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db.idx").string();
    {
        auto created = DiskManager::create(path, kIndexPageFlag);
        ASSERT_TRUE(created.ok()) << created.status().message();
        DiskManager& disk = created.value();
        EXPECT_EQ(disk.firstId(), kIndexPageFlag);
        EXPECT_EQ(disk.pageCount(), 0u);
        for (std::uint64_t n = 0; n < 3; ++n) {
            const PageId id = disk.allocatePage();
            EXPECT_EQ(id, kIndexPageFlag | n);
            PageBuffer page =
                pageWith(kIndexPageFlag | n, PageType::IndexLeaf, std::byte{static_cast<unsigned char>(n + 1)});
            const Status written = disk.writePage(kIndexPageFlag | n, PageSpan(page));
            ASSERT_TRUE(written.ok()) << written.message();
        }
        EXPECT_EQ(disk.pageCount(), 3u);
        ASSERT_TRUE(disk.sync().ok());

        PageBuffer out{};
        const Status read = disk.readPage(kIndexPageFlag | 1, PageSpan(out));
        ASSERT_TRUE(read.ok()) << read.message();
        EXPECT_EQ(out[200], std::byte{2});

        const Status pastEnd = disk.readPage(kIndexPageFlag | 3, PageSpan(out));
        EXPECT_EQ(pastEnd.code(), StatusCode::OutOfRange);
        EXPECT_EQ(pastEnd.message(), path + ": page " + std::to_string(kIndexPageFlag | 3) +
                                         " is past the end of the file (3 pages)");

        PageBuffer stray = pageWith(kIndexPageFlag | 5, PageType::IndexLeaf, std::byte{9});
        const Status strayWrite = disk.writePage(kIndexPageFlag | 5, PageSpan(stray));
        EXPECT_EQ(strayWrite.code(), StatusCode::OutOfRange);
        EXPECT_EQ(strayWrite.message().rfind(path, 0), 0u) << strayWrite.message();

        // The move constructor carries the first id.
        DiskManager moved(std::move(disk));
        EXPECT_EQ(moved.firstId(), kIndexPageFlag);
        const Status movedRead = moved.readPage(kIndexPageFlag | 2, PageSpan(out));
        ASSERT_TRUE(movedRead.ok()) << movedRead.message();
        EXPECT_EQ(out[200], std::byte{3});
    }

    const Bytes file = readBytes(path);
    ASSERT_EQ(file.size(), 3 * kPageSize);
    for (std::uint64_t n = 0; n < 3; ++n) {
        const std::span<const std::byte> page(file.data() + n * kPageSize, kPageSize);
        EXPECT_EQ(getU64(page, 8), kIndexPageFlag | n) << "page " << n;
        EXPECT_EQ(page[200], std::byte{static_cast<unsigned char>(n + 1)}) << "page " << n;
    }

    {
        auto opened = DiskManager::openReadWrite(path, kIndexPageFlag);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        EXPECT_EQ(opened.value().firstId(), kIndexPageFlag);
        EXPECT_EQ(opened.value().pageCount(), 3u);
        PageBuffer out{};
        const Status read = opened.value().readPage(kIndexPageFlag | 0, PageSpan(out));
        ASSERT_TRUE(read.ok()) << read.message();
        EXPECT_EQ(out[200], std::byte{1});
        EXPECT_EQ(opened.value().allocatePage(), kIndexPageFlag | 3);
    }
    {
        auto opened = DiskManager::openReadOnly(path, kIndexPageFlag);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        PageBuffer out{};
        const Status read = opened.value().readPage(kIndexPageFlag | 2, PageSpan(out));
        ASSERT_TRUE(read.ok()) << read.message();
        EXPECT_EQ(out[200], std::byte{3});
    }
    {
        auto opened = DiskManager::openForRecovery(path, kIndexPageFlag);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        PageBuffer out{};
        const Status read = opened.value().readPage(kIndexPageFlag | 1, PageSpan(out));
        ASSERT_TRUE(read.ok()) << read.message();
        EXPECT_EQ(out[200], std::byte{2});
    }

    // A page at offset 1 whose header names page 2 fails the header id check.
    Bytes damaged = file;
    PageBuffer wrong = pageWith(kIndexPageFlag | 2, PageType::IndexLeaf, std::byte{7});
    sealChecksum(PageSpan(wrong));
    std::copy(wrong.begin(), wrong.end(), damaged.begin() + kPageSize);
    writeBytes(path, damaged);
    {
        auto opened = DiskManager::openReadOnly(path, kIndexPageFlag);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        PageBuffer out{};
        const Status read = opened.value().readPage(kIndexPageFlag | 1, PageSpan(out));
        EXPECT_EQ(read.code(), StatusCode::Corruption);
        EXPECT_EQ(read.message(), path + ": page " + std::to_string(kIndexPageFlag | 1) +
                                      ": header holds page id " +
                                      std::to_string(kIndexPageFlag | 2));
        EXPECT_TRUE(allZero(out));
    }

    const std::string exclusivePath = (dir.path() / "fresh.idx").string();
    auto exclusive = DiskManager::createExclusive(exclusivePath, kIndexPageFlag);
    ASSERT_TRUE(exclusive.ok()) << exclusive.status().message();
    EXPECT_EQ(exclusive.value().firstId(), kIndexPageFlag);
    EXPECT_EQ(exclusive.value().allocatePage(), kIndexPageFlag | 0);
}

// M-001-S6-jjoa
TEST(IndexPageAddress, M_001_S6_jjoa_bplx_firstIdZeroKeepsMilestoneThreeBehaviour) {
    TempDir dir;
    for (const bool explicitZero : {false, true}) {
        const std::string path =
            (dir.path() / (explicitZero ? "explicit.db" : "default.db")).string();
        {
            auto created = explicitZero ? DiskManager::create(path, 0) : DiskManager::create(path);
            ASSERT_TRUE(created.ok()) << created.status().message();
            DiskManager& disk = created.value();
            EXPECT_EQ(disk.firstId(), 0u);
            for (PageId n = 0; n < 2; ++n) {
                EXPECT_EQ(disk.allocatePage(), n);
                PageBuffer page =
                    pageWith(n, PageType::UserRecords, std::byte{static_cast<unsigned char>(n + 5)});
                const Status written = disk.writePage(n, PageSpan(page));
                ASSERT_TRUE(written.ok()) << written.message();
            }
            PageBuffer out{};
            const Status pastEnd = disk.readPage(2, PageSpan(out));
            EXPECT_EQ(pastEnd.code(), StatusCode::OutOfRange);
            EXPECT_EQ(pastEnd.message(), path + ": page 2 is past the end of the file (2 pages)");
            EXPECT_TRUE(allZero(out));
            ASSERT_TRUE(disk.sync().ok());
        }
        const Bytes file = readBytes(path);
        ASSERT_EQ(file.size(), 2 * kPageSize);
        for (PageId n = 0; n < 2; ++n) {
            const std::span<const std::byte> page(file.data() + n * kPageSize, kPageSize);
            EXPECT_EQ(getU64(page, 8), n);
            EXPECT_EQ(page[200], std::byte{static_cast<unsigned char>(n + 5)});
        }
        auto opened = DiskManager::openReadOnly(path);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        EXPECT_EQ(opened.value().firstId(), 0u);
        PageBuffer out{};
        const Status read = opened.value().readPage(1, PageSpan(out));
        ASSERT_TRUE(read.ok()) << read.message();
        EXPECT_EQ(out[200], std::byte{6});
    }
}

// M-001-S9-jjoa
TEST(IndexPageAddress, M_001_S9_jjoa_bplx_pageIdBelowFirstIdIsOutOfRange) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db.idx").string();
    auto created = DiskManager::create(path, kIndexPageFlag);
    ASSERT_TRUE(created.ok()) << created.status().message();
    DiskManager& disk = created.value();
    ASSERT_EQ(disk.allocatePage(), kIndexPageFlag | 0);
    PageBuffer page = pageWith(kIndexPageFlag | 0, PageType::IndexLeaf, std::byte{1});
    const Status written = disk.writePage(kIndexPageFlag | 0, PageSpan(page));
    ASSERT_TRUE(written.ok()) << written.message();

    for (const PageId below : {PageId{12345}, kIndexPageFlag - 1}) {
        PageBuffer out;
        out.fill(std::byte{0x5A});
        const Status read = disk.readPage(below, PageSpan(out));
        EXPECT_EQ(read.code(), StatusCode::OutOfRange) << read.message();
        EXPECT_EQ(read.message().rfind(path, 0), 0u) << read.message();
        EXPECT_NE(read.message().find(std::to_string(below)), std::string::npos)
            << read.message();
        EXPECT_TRUE(allZero(out));
    }
}

}  // namespace
