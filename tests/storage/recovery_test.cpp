#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "storage/disk_manager.h"
#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/recovery.h"
#include "storage/slotted_page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"

namespace {

using graphstore::storage::DiskManager;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::initPage;
using graphstore::storage::kPageSize;
using graphstore::storage::Lsn;
using graphstore::storage::PageId;
using graphstore::storage::PageImage;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::recoverStore;
using graphstore::storage::Result;
using graphstore::storage::RecoveryReport;
using graphstore::storage::sealChecksum;
using graphstore::storage::setPageLsn;
using graphstore::storage::SlottedPage;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::walPathFor;
using graphstore::storage::WriteAheadLog;
using graphstore::test::TempDir;
using graphstore::test::durable::Bytes;
using graphstore::test::durable::copyFile;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::pageTypesInFileOrder;
using graphstore::test::durable::readBytes;
using graphstore::test::durable::writeBytes;

constexpr std::uint64_t kNoCheckpoint = 1000000;

DurableOptions noCheckpoints() {
    DurableOptions options;
    options.checkpointRecords = kNoCheckpoint;
    return options;
}

// Five users on one user page and the friendships 0-1 and 1-2 on one friend
// page, checkpointed so the data file holds them and the log is empty.
std::unique_ptr<DurableStore> checkpointedBase(const std::string& path) {
    auto store = mustOpen(path, noCheckpoints());
    if (store == nullptr) {
        return nullptr;
    }
    for (std::uint64_t id = 0; id < 5; ++id) {
        const Status added = store->addUser({id, "base " + std::to_string(id), 1960 + id,
                                             50000 + id, {}});
        EXPECT_TRUE(added.ok()) << added.message();
    }
    EXPECT_TRUE(store->addFriendship(0, 1).ok());
    EXPECT_TRUE(store->addFriendship(1, 2).ok());
    const Status checkpointed = store->checkpoint();
    EXPECT_TRUE(checkpointed.ok()) << checkpointed.message();
    return store;
}

Result<RecoveryReport> recoverFiles(const std::string& dataPath, const std::string& walPath) {
    auto disk = DiskManager::openForRecovery(dataPath);
    if (!disk.ok()) {
        return disk.status();
    }
    auto log = WriteAheadLog::open(walPath);
    if (!log.ok()) {
        return log.status();
    }
    return recoverStore(disk.value(), log.value());
}

// M-002-S3-rzxd
TEST(Recovery, M_002_S3_rzxd_missingPageWritesAreRebuiltFromTheLog) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string crashData = (dir.path() / "crash.db").string();
    const std::string crashWal = (dir.path() / "crash.db.wal").string();
    auto store = checkpointedBase(path);
    ASSERT_NE(store, nullptr);
    // The data file as it stood before the last 10 logged writes reached it.
    copyFile(path, crashData);

    for (std::uint64_t id = 5; id < 10; ++id) {
        const Status added = store->addUser({id, "late " + std::to_string(id), 1999, 60000, {}});
        ASSERT_TRUE(added.ok()) << added.message();
    }
    for (std::uint64_t id = 5; id < 10; ++id) {
        const Status added = store->addFriendship(id - 5, id);
        ASSERT_TRUE(added.ok()) << added.message();
    }
    ASSERT_EQ(store->logRecordCount(), 10u);
    copyFile(walPathFor(path), crashWal);
    const Status closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
    store.reset();
    const Bytes reference = readBytes(path);
    ASSERT_NE(readBytes(crashData), reference);

    auto report = recoverFiles(crashData, crashWal);
    ASSERT_TRUE(report.ok()) << report.status().message();
    EXPECT_EQ(report.value().recordsScanned, 10u);
    EXPECT_GE(report.value().imagesApplied, 10u);
    EXPECT_EQ(report.value().imagesSkipped, 0u);
    EXPECT_EQ(report.value().pagesRepaired, 0u);
    EXPECT_EQ(report.value().recordsCut, 0u);
    EXPECT_EQ(report.value().tornBytesCut, 0u);
    EXPECT_TRUE(readBytes(crashData) == reference);
}

// M-002-S4-rzxd
TEST(Recovery, M_002_S4_rzxd_tornHoleAndRaggedPagesAreRepaired) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string crashData = (dir.path() / "crash.db").string();
    const std::string crashWal = (dir.path() / "crash.db.wal").string();
    auto store = checkpointedBase(path);
    ASSERT_NE(store, nullptr);
    copyFile(path, crashData);

    // Each record touches the meta page; the first also the user page and the
    // second the friend page, so every page of the file has a logged image.
    ASSERT_TRUE(store->addUser({5, "late", 1999, 60000, {}}).ok());
    ASSERT_TRUE(store->addFriendship(0, 5).ok());
    copyFile(walPathFor(path), crashWal);
    const Status closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
    store.reset();
    const Bytes reference = readBytes(path);

    const std::vector<PageType> types = pageTypesInFileOrder(crashData);
    ASSERT_GE(types.size(), 3u);
    ASSERT_EQ(types.front(), PageType::Meta);
    const PageId lastPage = types.size() - 1;
    ASSERT_EQ(types[lastPage], PageType::FriendRecords);
    PageId userPage = 0;
    for (PageId id = 0; id < types.size(); ++id) {
        if (types[id] == PageType::UserRecords) {
            userPage = id;
        }
    }
    ASSERT_GT(userPage, 0u);
    ASSERT_LT(userPage, lastPage);

    Bytes damaged = readBytes(crashData);
    // Torn meta page: its second half never reached the file.
    std::fill(damaged.begin() + kPageSize / 2, damaged.begin() + kPageSize, std::byte{0xAB});
    // Zero-filled hole where the user page was.
    std::fill(damaged.begin() + userPage * kPageSize, damaged.begin() + (userPage + 1) * kPageSize,
              std::byte{0});
    // The file ends 904 bytes into the friend page.
    damaged.resize(lastPage * kPageSize + 904);
    writeBytes(crashData, damaged);

    auto report = recoverFiles(crashData, crashWal);
    ASSERT_TRUE(report.ok()) << report.status().message();
    EXPECT_EQ(report.value().pagesRepaired, 3u);
    EXPECT_TRUE(readBytes(crashData) == reference);
}

// M-002-S5-rzxd
TEST(Recovery, M_002_S5_rzxd_secondRecoveryAppliesNothing) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string crashData = (dir.path() / "crash.db").string();
    const std::string crashWal = (dir.path() / "crash.db.wal").string();
    auto store = checkpointedBase(path);
    ASSERT_NE(store, nullptr);
    copyFile(path, crashData);
    for (std::uint64_t id = 5; id < 8; ++id) {
        ASSERT_TRUE(store->addUser({id, "late", 1999, 60000, {}}).ok());
        ASSERT_TRUE(store->addFriendship(id, id - 5).ok());
    }
    copyFile(walPathFor(path), crashWal);
    store.reset();

    auto first = recoverFiles(crashData, crashWal);
    ASSERT_TRUE(first.ok()) << first.status().message();
    EXPECT_GT(first.value().imagesApplied, 0u);
    const Bytes afterFirst = readBytes(crashData);
    const Bytes walAfterFirst = readBytes(crashWal);

    auto second = recoverFiles(crashData, crashWal);
    ASSERT_TRUE(second.ok()) << second.status().message();
    EXPECT_EQ(second.value().imagesApplied, 0u);
    EXPECT_EQ(second.value().pagesRepaired, 0u);
    EXPECT_EQ(second.value().imagesSkipped,
              first.value().imagesApplied + first.value().imagesSkipped);
    EXPECT_EQ(second.value().recordsScanned, first.value().recordsScanned);
    EXPECT_TRUE(readBytes(crashData) == afterFirst);
    EXPECT_TRUE(readBytes(crashWal) == walAfterFirst);
}

// M-002-S6-rzxd
TEST(Recovery, M_002_S6_rzxd_unrepairablePageAndGapRecordAreCorruption) {
    {
        TempDir dir;
        const std::string path = (dir.path() / "store.db").string();
        auto store = checkpointedBase(path);
        ASSERT_NE(store, nullptr);
        // This record holds the meta and friend pages, never the user page.
        ASSERT_TRUE(store->addFriendship(2, 3).ok());
        store.reset();

        const std::vector<PageType> types = pageTypesInFileOrder(path);
        PageId userPage = 0;
        for (PageId id = 0; id < types.size(); ++id) {
            if (types[id] == PageType::UserRecords) {
                userPage = id;
            }
        }
        ASSERT_GT(userPage, 0u);
        Bytes bytes = readBytes(path);
        bytes[userPage * kPageSize + 100] ^= std::byte{0x01};
        writeBytes(path, bytes);

        auto opened = DurableStore::open(path);
        ASSERT_FALSE(opened.ok());
        EXPECT_EQ(opened.status().code(), StatusCode::Corruption);
        EXPECT_NE(opened.status().message().find(path), std::string::npos)
            << opened.status().message();
        EXPECT_NE(opened.status().message().find("page " + std::to_string(userPage)),
                  std::string::npos)
            << opened.status().message();
    }
    {
        TempDir dir;
        const std::string path = (dir.path() / "store.db").string();
        {
            auto store = checkpointedBase(path);
            ASSERT_NE(store, nullptr);
            ASSERT_TRUE(store->close().ok());
        }
        const PageId pageCount = std::filesystem::file_size(path) / kPageSize;
        const PageId gapPage = pageCount + 2;
        {
            auto log = WriteAheadLog::open(walPathFor(path));
            ASSERT_TRUE(log.ok()) << log.status().message();
            PageImage image{gapPage, {}};
            const PageSpan page(image.bytes);
            initPage(page, gapPage, PageType::FriendRecords);
            SlottedPage::format(page);
            setPageLsn(page, log.value().nextLsn());
            sealChecksum(page);
            auto lsn = log.value().append(std::span<const PageImage>(&image, 1));
            ASSERT_TRUE(lsn.ok()) << lsn.status().message();
            const Status flushed = log.value().flushTo(lsn.value());
            ASSERT_TRUE(flushed.ok()) << flushed.message();
        }

        auto opened = DurableStore::open(path);
        ASSERT_FALSE(opened.ok());
        EXPECT_EQ(opened.status().code(), StatusCode::Corruption);
        EXPECT_NE(opened.status().message().find(path), std::string::npos)
            << opened.status().message();
        EXPECT_NE(opened.status().message().find("page " + std::to_string(gapPage)),
                  std::string::npos)
            << opened.status().message();
    }
}

}  // namespace
