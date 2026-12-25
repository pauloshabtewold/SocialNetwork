// Not covered here, by ruling PD-016: the EINTR retry and the short-transfer
// continuation of the pread/pwrite loops, and the fallback to fsync when
// fcntl(F_FULLFSYNC) fails. Regular files on APFS or ext4 do not trigger those
// branches without fault injection.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/status.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::DiskManager;
using graphstore::storage::initPage;
using graphstore::storage::kPageHeaderSize;
using graphstore::storage::kPageSize;
using graphstore::storage::PageId;
using graphstore::storage::pageId;
using graphstore::storage::pageLsn;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::pageType;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::test::TempDir;

using PageBuffer = std::array<std::byte, kPageSize>;

PageType typeFor(PageId id) {
    return id % 2 == 0 ? PageType::UserRecords : PageType::FriendRecords;
}

// A page with a valid header for id and payload bytes [32,4096) from rng.
PageBuffer randomPage(PageId id, std::mt19937& rng) {
    PageBuffer page{};
    initPage(PageSpan(page), id, typeFor(id));
    std::uniform_int_distribution<int> byteDist(0, 255);
    for (std::size_t i = kPageHeaderSize; i < kPageSize; ++i) {
        page[i] = static_cast<std::byte>(byteDist(rng));
    }
    return page;
}

bool allZero(const PageBuffer& page) {
    return std::all_of(page.begin(), page.end(), [](std::byte b) { return b == std::byte{0}; });
}

// Creates path, allocates count pages and writes a seeded random page to each.
// The returned buffers hold exactly what writePage was handed, checksum stamped.
std::vector<PageBuffer> writeRandomFile(const std::string& path, std::size_t count,
                                        std::uint32_t seed) {
    std::vector<PageBuffer> pages;
    auto created = DiskManager::create(path);
    EXPECT_TRUE(created.ok()) << created.status().message();
    if (!created.ok()) {
        return pages;
    }
    DiskManager disk = std::move(created).value();
    std::mt19937 rng(seed);
    for (std::size_t i = 0; i < count; ++i) {
        const PageId id = disk.allocatePage();
        EXPECT_EQ(id, i);
        pages.push_back(randomPage(id, rng));
    }
    for (std::size_t i = 0; i < count; ++i) {
        const Status written = disk.writePage(i, PageSpan(pages[i]));
        EXPECT_TRUE(written.ok()) << written.message();
    }
    const Status synced = disk.sync();
    EXPECT_TRUE(synced.ok()) << synced.message();
    return pages;
}

void readBackUnchanged(DiskManager& disk, PageId id, const PageBuffer& expected) {
    PageBuffer out{};
    const Status read = disk.readPage(id, PageSpan(out));
    ASSERT_TRUE(read.ok()) << "page " << id << ": " << read.message();
    EXPECT_TRUE(out == expected) << "page " << id << " bytes differ";
}

// M-001-S2-xfkd
TEST(DiskManager, M_001_S2_xfkd_randomPayloadRoundTripOver200Pages) {
    TempDir dir;
    const std::string path = (dir.path() / "pages.db").string();
    auto created = DiskManager::create(path);
    ASSERT_TRUE(created.ok()) << created.status().message();
    DiskManager disk = std::move(created).value();

    constexpr std::size_t kPages = 200;
    std::mt19937 rng(20261225u);
    std::vector<PageBuffer> pages;
    for (std::size_t i = 0; i < kPages; ++i) {
        const PageId id = disk.allocatePage();
        ASSERT_EQ(id, i);
        pages.push_back(randomPage(id, rng));
    }
    ASSERT_EQ(disk.pageCount(), 200u);

    std::vector<PageId> order(kPages);
    std::iota(order.begin(), order.end(), PageId{0});
    std::shuffle(order.begin(), order.end(), rng);
    for (PageId id : order) {
        const Status written = disk.writePage(id, PageSpan(pages[id]));
        ASSERT_TRUE(written.ok()) << "page " << id << ": " << written.message();
    }

    for (PageId id = 0; id < kPages; ++id) {
        PageBuffer out{};
        const Status read = disk.readPage(id, PageSpan(out));
        ASSERT_TRUE(read.ok()) << "page " << id << ": " << read.message();
        EXPECT_TRUE(out == pages[id]) << "page " << id << " bytes differ";
        EXPECT_EQ(pageId(out), id);
        EXPECT_EQ(pageType(out), typeFor(id));
        EXPECT_EQ(pageLsn(out), 0u);
    }
}

// M-001-S3-xfkd
TEST(DiskManager, M_001_S3_xfkd_flippedBitIsCorruptionForThatPageOnly) {
    TempDir dir;
    const std::string path = (dir.path() / "flip.db").string();
    const std::vector<PageBuffer> pages = writeRandomFile(path, 4, 3u);
    ASSERT_EQ(pages.size(), 4u);

    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        ASSERT_TRUE(file);
        const std::streamoff offset = 2 * static_cast<std::streamoff>(kPageSize) + 1000;
        file.seekg(offset);
        char byte = 0;
        file.read(&byte, 1);
        byte = static_cast<char>(byte ^ 0x10);
        file.seekp(offset);
        file.write(&byte, 1);
        ASSERT_TRUE(file);
    }

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();

    PageBuffer out;
    out.fill(std::byte{0xAA});
    const Status read = disk.readPage(2, PageSpan(out));
    EXPECT_EQ(read.code(), StatusCode::Corruption);
    EXPECT_EQ(read.message(), path + ": page 2: checksum mismatch");
    EXPECT_TRUE(allZero(out)) << "damaged bytes reached the caller";

    readBackUnchanged(disk, 1, pages[1]);
    readBackUnchanged(disk, 3, pages[3]);
}

// M-001-S4-xfkd
TEST(DiskManager, M_001_S4_xfkd_page4BytesAtPage5IsPageIdMismatch) {
    TempDir dir;
    const std::string path = (dir.path() / "misplaced.db").string();
    const std::vector<PageBuffer> pages = writeRandomFile(path, 6, 4u);
    ASSERT_EQ(pages.size(), 6u);

    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        ASSERT_TRUE(file);
        std::vector<char> page4(kPageSize);
        file.seekg(4 * static_cast<std::streamoff>(kPageSize));
        file.read(page4.data(), static_cast<std::streamsize>(page4.size()));
        file.seekp(5 * static_cast<std::streamoff>(kPageSize));
        file.write(page4.data(), static_cast<std::streamsize>(page4.size()));
        ASSERT_TRUE(file);
    }

    auto opened = DiskManager::openReadOnly(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();

    PageBuffer out;
    out.fill(std::byte{0xAA});
    const Status read = disk.readPage(5, PageSpan(out));
    EXPECT_EQ(read.code(), StatusCode::Corruption);
    EXPECT_EQ(read.message(), path + ": page 5: header holds page id 4");
    EXPECT_TRUE(allZero(out)) << "misplaced bytes reached the caller";

    readBackUnchanged(disk, 4, pages[4]);
}

// M-001-S5-xfkd
TEST(DiskManager, M_001_S5_xfkd_reopenReadOnlyKeepsPageCount) {
    TempDir dir;
    const std::string path = (dir.path() / "reopen.db").string();
    const std::vector<PageBuffer> pages = writeRandomFile(path, 7, 5u);
    ASSERT_EQ(pages.size(), 7u);

    auto opened = DiskManager::openReadOnly(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    EXPECT_EQ(disk.path(), path);
    ASSERT_EQ(disk.pageCount(), 7u);
    for (PageId id = 0; id < 7; ++id) {
        readBackUnchanged(disk, id, pages[id]);
    }
}

// M-001-S6-xfkd
TEST(DiskManager, M_001_S6_xfkd_readPastEndIsOutOfRangeAndZeroFilled) {
    TempDir dir;
    const std::string path = (dir.path() / "short.db").string();
    const std::vector<PageBuffer> pages = writeRandomFile(path, 3, 6u);
    ASSERT_EQ(pages.size(), 3u);

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    ASSERT_EQ(disk.pageCount(), 3u);

    PageBuffer out{};
    const Status read = disk.readPage(3, PageSpan(out));
    EXPECT_EQ(read.code(), StatusCode::OutOfRange);
    EXPECT_EQ(read.message(), path + ": page 3 is past the end of the file (3 pages)");
    EXPECT_TRUE(allZero(out));
}

// M-001-S7-xfkd
TEST(DiskManager, M_001_S7_xfkd_fileOf5000BytesIsRefusedAtOpen) {
    TempDir dir;
    const std::string path = (dir.path() / "ragged.db").string();
    {
        std::ofstream file(path, std::ios::binary);
        ASSERT_TRUE(file);
        const std::vector<char> bytes(5000, 'x');
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        ASSERT_TRUE(file);
    }
    ASSERT_EQ(std::filesystem::file_size(path), 5000u);

    const std::string expected =
        path + ": file size 5000 is not a multiple of the 4096-byte page size";

    auto readWrite = DiskManager::openReadWrite(path);
    ASSERT_FALSE(readWrite.ok());
    EXPECT_EQ(readWrite.status().code(), StatusCode::Corruption);
    EXPECT_EQ(readWrite.status().message(), expected);

    auto readOnly = DiskManager::openReadOnly(path);
    ASSERT_FALSE(readOnly.ok());
    EXPECT_EQ(readOnly.status().code(), StatusCode::Corruption);
    EXPECT_EQ(readOnly.status().message(), expected);
}

TEST(DiskManager, writePageOfUnallocatedIdIsOutOfRange) {
    TempDir dir;
    const std::string path = (dir.path() / "unallocated.db").string();
    auto created = DiskManager::create(path);
    ASSERT_TRUE(created.ok()) << created.status().message();
    DiskManager disk = std::move(created).value();
    ASSERT_EQ(disk.allocatePage(), 0u);

    PageBuffer page{};
    initPage(PageSpan(page), 1, PageType::UserRecords);
    const Status written = disk.writePage(1, PageSpan(page));
    EXPECT_EQ(written.code(), StatusCode::OutOfRange);
    EXPECT_EQ(written.message().rfind(path, 0), 0u) << written.message();
}

TEST(DiskManager, syncOnTempFileIsOk) {
    TempDir dir;
    const std::string path = (dir.path() / "sync.db").string();
    auto created = DiskManager::create(path);
    ASSERT_TRUE(created.ok()) << created.status().message();
    DiskManager disk = std::move(created).value();
    PageBuffer page{};
    initPage(PageSpan(page), disk.allocatePage(), PageType::Meta);
    ASSERT_TRUE(disk.writePage(0, PageSpan(page)).ok());
    const Status synced = disk.sync();
    EXPECT_TRUE(synced.ok()) << synced.message();
    EXPECT_EQ(synced.code(), StatusCode::Ok);
}

}  // namespace
