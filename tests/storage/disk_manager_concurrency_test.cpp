#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "storage/disk_manager.h"
#include "storage/file_util.h"
#include "storage/page.h"
#include "storage/status.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::DiskManager;
using graphstore::storage::errnoText;
using graphstore::storage::initPage;
using graphstore::storage::kPageHeaderSize;
using graphstore::storage::kPageSize;
using graphstore::storage::PageId;
using graphstore::storage::pageId;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::Status;
using graphstore::test::TempDir;

using PageBuffer = std::array<std::byte, kPageSize>;

PageBuffer idPage(PageId id) {
    PageBuffer page{};
    initPage(PageSpan(page), id, PageType::UserRecords);
    for (std::size_t b = kPageHeaderSize; b < kPageSize; ++b) {
        page[b] = static_cast<std::byte>((id + b) & 0xFF);
    }
    return page;
}

// M-001-S5-dsru
TEST(DiskManagerConcurrency, M_001_S5_dsru_readersOfFirst100PagesWhileOneThreadAppends100) {
    TempDir dir;
    const std::string path = (dir.path() / "pages.db").string();
    {
        auto created = DiskManager::create(path);
        ASSERT_TRUE(created.ok()) << created.status().message();
        DiskManager disk = std::move(created).value();
        for (PageId i = 0; i < 100; ++i) {
            const PageId id = disk.allocatePage();
            ASSERT_EQ(id, i);
            PageBuffer page = idPage(id);
            const Status written = disk.writePage(id, PageSpan(page));
            ASSERT_TRUE(written.ok()) << written.message();
        }
        const Status synced = disk.sync();
        ASSERT_TRUE(synced.ok()) << synced.message();
    }

    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    ASSERT_EQ(disk.pageCount(), 100u);

    constexpr int kReaders = 4;
    constexpr int kRounds = 5;
    std::atomic<int> failedReads{0};
    std::atomic<int> wrongIds{0};
    std::atomic<int> okReads{0};
    std::atomic<int> wrongAllocations{0};
    std::atomic<int> failedWrites{0};

    std::vector<std::thread> readers;
    for (int r = 0; r < kReaders; ++r) {
        readers.emplace_back([&] {
            PageBuffer out{};
            for (int round = 0; round < kRounds; ++round) {
                for (PageId id = 0; id < 100; ++id) {
                    const Status read = disk.readPage(id, PageSpan(out));
                    if (!read.ok()) {
                        failedReads.fetch_add(1);
                        continue;
                    }
                    okReads.fetch_add(1);
                    if (pageId(out) != id) {
                        wrongIds.fetch_add(1);
                    }
                }
            }
        });
    }
    std::thread writer([&] {
        for (PageId i = 100; i < 200; ++i) {
            const PageId id = disk.allocatePage();
            if (id != i) {
                wrongAllocations.fetch_add(1);
            }
            PageBuffer page = idPage(id);
            if (!disk.writePage(id, PageSpan(page)).ok()) {
                failedWrites.fetch_add(1);
            }
        }
    });
    for (std::thread& t : readers) {
        t.join();
    }
    writer.join();

    EXPECT_EQ(failedReads.load(), 0);
    EXPECT_EQ(wrongIds.load(), 0);
    EXPECT_EQ(okReads.load(), 2000);
    EXPECT_EQ(wrongAllocations.load(), 0);
    EXPECT_EQ(failedWrites.load(), 0);
    EXPECT_EQ(disk.pageCount(), 200u);

    PageBuffer out{};
    for (PageId id = 100; id < 200; ++id) {
        const Status read = disk.readPage(id, PageSpan(out));
        ASSERT_TRUE(read.ok()) << "page " << id << ": " << read.message();
        EXPECT_EQ(pageId(out), id);
    }
}

// M-001-S5-dsru (M-001-AC11)
TEST(DiskManagerConcurrency, M_001_S5_dsru_errnoTextFromEightThreadsEqualsStrerror) {
    const std::string expected(std::strerror(ENOENT));
    ASSERT_FALSE(expected.empty());

    constexpr int kThreads = 8;
    constexpr int kCalls = 1000;
    std::atomic<int> mismatches{0};
    std::atomic<int> calls{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < kCalls; ++i) {
                if (errnoText(ENOENT) != expected) {
                    mismatches.fetch_add(1);
                }
                calls.fetch_add(1);
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    EXPECT_EQ(calls.load(), 8000);
    EXPECT_EQ(mismatches.load(), 0);
}

}  // namespace
