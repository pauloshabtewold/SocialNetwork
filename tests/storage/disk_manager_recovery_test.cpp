#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/status.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::DiskManager;
using graphstore::storage::initPage;
using graphstore::storage::kPageSize;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::test::TempDir;

using PageBuffer = std::array<std::byte, kPageSize>;

TEST(RaggedFileOpen, M_001_S6_rzxd_openForRecoveryAcceptsRaggedTail) {
    TempDir dir;
    const std::string path = (dir.path() / "ragged.gsdb").string();
    {
        auto created = DiskManager::create(path);
        ASSERT_TRUE(created.ok()) << created.status().message();
        DiskManager disk = std::move(created).value();
        PageBuffer page{};
        initPage(PageSpan(page), disk.allocatePage(), PageType::UserRecords);
        const Status written = disk.writePage(0, PageSpan(page));
        ASSERT_TRUE(written.ok()) << written.message();
        const Status synced = disk.sync();
        ASSERT_TRUE(synced.ok()) << synced.message();
    }
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        const std::string tail(904, '\x33');
        out.write(tail.data(), static_cast<std::streamsize>(tail.size()));
    }
    ASSERT_EQ(std::filesystem::file_size(path), 5000u);

    {
        auto recovered = DiskManager::openForRecovery(path);
        ASSERT_TRUE(recovered.ok()) << recovered.status().message();
        DiskManager disk = std::move(recovered).value();
        EXPECT_EQ(disk.pageCount(), 2u);
        PageBuffer out{};
        const Status first = disk.readPage(0, PageSpan(out));
        EXPECT_TRUE(first.ok()) << first.message();
        const Status partial = disk.readPage(1, PageSpan(out));
        EXPECT_EQ(partial.code(), StatusCode::OutOfRange) << partial.message();
    }

    auto readOnly = DiskManager::openReadOnly(path);
    ASSERT_FALSE(readOnly.ok());
    EXPECT_EQ(readOnly.status().code(), StatusCode::Corruption);
    EXPECT_NE(readOnly.status().message().find("5000"), std::string::npos)
        << readOnly.status().message();

    auto exclusive = DiskManager::createExclusive(path);
    ASSERT_FALSE(exclusive.ok());
    EXPECT_EQ(exclusive.status().code(), StatusCode::IoError);
    EXPECT_EQ(std::filesystem::file_size(path), 5000u);

    auto fresh = DiskManager::createExclusive((dir.path() / "fresh.gsdb").string());
    ASSERT_TRUE(fresh.ok()) << fresh.status().message();
    EXPECT_EQ(fresh.value().pageCount(), 0u);
}

}  // namespace
