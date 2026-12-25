#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/recovery.h"
#include "storage/status.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"

namespace {

using graphstore::storage::DiskManager;
using graphstore::storage::initPage;
using graphstore::storage::kIndexPageFlag;
using graphstore::storage::kPageSize;
using graphstore::storage::Lsn;
using graphstore::storage::PageId;
using graphstore::storage::PageImage;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::recoverStore;
using graphstore::storage::RecoveryReport;
using graphstore::storage::Result;
using graphstore::storage::sealChecksum;
using graphstore::storage::setPageLsn;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::WriteAheadLog;
using graphstore::test::TempDir;
using graphstore::test::durable::Bytes;
using graphstore::test::durable::readBytes;

using Record = std::vector<PageImage>;

// post: a sealed image of page id at log LSN lsn, its payload byte 100 = fill
PageImage image(PageId id, Lsn lsn, std::byte fill) {
    PageImage out;
    out.id = id;
    const PageType type = (id & kIndexPageFlag) != 0 ? PageType::IndexLeaf : PageType::UserRecords;
    initPage(PageSpan(out.bytes), id, type);
    out.bytes[100] = fill;
    setPageLsn(PageSpan(out.bytes), lsn);
    sealChecksum(PageSpan(out.bytes));
    return out;
}

void writeLog(const std::string& path, Lsn startLsn, const std::vector<Record>& records) {
    const Status fresh = WriteAheadLog::writeFresh(path, startLsn);
    ASSERT_TRUE(fresh.ok()) << fresh.message();
    auto log = WriteAheadLog::open(path);
    ASSERT_TRUE(log.ok()) << log.status().message();
    for (const Record& record : records) {
        auto appended = log.value().append(record);
        ASSERT_TRUE(appended.ok()) << appended.status().message();
        const Status flushed = log.value().flushTo(appended.value());
        ASSERT_TRUE(flushed.ok()) << flushed.message();
    }
}

void createEmpty(const std::string& path) {
    auto created = DiskManager::create(path);
    ASSERT_TRUE(created.ok()) << created.status().message();
}

Bytes concat(const std::vector<PageImage>& pages) {
    Bytes out;
    for (const PageImage& page : pages) {
        out.insert(out.end(), page.bytes.begin(), page.bytes.end());
    }
    return out;
}

// Data pages 0..2 and index pages kIndexPageFlag|0..2, index page 0 written
// twice. Record 4 holds only an index image, so dropping the index images
// leaves records 1..3 with the same LSNs.
struct MixedLog {
    PageImage d0 = image(0, 1, std::byte{0x11});
    PageImage i0 = image(kIndexPageFlag | 0, 1, std::byte{0x21});
    PageImage d1 = image(1, 2, std::byte{0x12});
    PageImage i1 = image(kIndexPageFlag | 1, 3, std::byte{0x22});
    PageImage i2 = image(kIndexPageFlag | 2, 3, std::byte{0x23});
    PageImage d2 = image(2, 3, std::byte{0x13});
    PageImage i0b = image(kIndexPageFlag | 0, 4, std::byte{0x24});

    std::vector<Record> mixed() const {
        return {{d0, i0}, {d1}, {i1, i2, d2}, {i0b}};
    }
    std::vector<Record> dataOnly() const {
        return {{d0}, {d1}, {d2}};
    }
    Bytes dataBytes() const {
        return concat({d0, d1, d2});
    }
    Bytes indexBytes() const {
        return concat({i0b, i1, i2});
    }
};

Result<RecoveryReport> recoverBoth(const std::string& dataPath, const std::string& indexPath,
                                   const std::string& walPath) {
    auto data = DiskManager::openForRecovery(dataPath);
    if (!data.ok()) {
        return data.status();
    }
    auto index = DiskManager::openForRecovery(indexPath, kIndexPageFlag);
    if (!index.ok()) {
        return index.status();
    }
    auto log = WriteAheadLog::open(walPath);
    if (!log.ok()) {
        return log.status();
    }
    return recoverStore(data.value(), &index.value(), log.value());
}

Result<RecoveryReport> recoverDataOnly(const std::string& dataPath, const std::string& walPath) {
    auto data = DiskManager::openForRecovery(dataPath);
    if (!data.ok()) {
        return data.status();
    }
    auto log = WriteAheadLog::open(walPath);
    if (!log.ok()) {
        return log.status();
    }
    return recoverStore(data.value(), log.value());
}

// M-001-S2-jjoa
TEST(IndexRecovery, M_001_S2_jjoa_bplx_mixedLogRedoesBothFilesByteEqual) {
    TempDir dir;
    const std::string dataPath = (dir.path() / "store.db").string();
    const std::string indexPath = (dir.path() / "store.db.idx").string();
    const std::string walPath = (dir.path() / "store.db.wal").string();
    const std::string plainData = (dir.path() / "plain.db").string();
    const std::string plainWal = (dir.path() / "plain.db.wal").string();
    const MixedLog pages;
    createEmpty(dataPath);
    createEmpty(indexPath);
    createEmpty(plainData);
    writeLog(walPath, 1, pages.mixed());
    writeLog(plainWal, 1, pages.dataOnly());

    auto report = recoverBoth(dataPath, indexPath, walPath);
    ASSERT_TRUE(report.ok()) << report.status().message();
    EXPECT_EQ(report.value().recordsScanned, 4u);
    EXPECT_EQ(report.value().imagesApplied, 3u);
    EXPECT_EQ(report.value().imagesSkipped, 0u);
    EXPECT_EQ(report.value().pagesRepaired, 0u);
    EXPECT_EQ(report.value().indexImagesApplied, 4u);
    EXPECT_EQ(report.value().indexImagesSkipped, 0u);
    EXPECT_EQ(report.value().indexPagesRepaired, 0u);
    EXPECT_EQ(report.value().indexRebuilt, 0u);
    EXPECT_TRUE(readBytes(dataPath) == pages.dataBytes());
    EXPECT_TRUE(readBytes(indexPath) == pages.indexBytes());

    auto plain = recoverDataOnly(plainData, plainWal);
    ASSERT_TRUE(plain.ok()) << plain.status().message();
    EXPECT_EQ(report.value().imagesApplied, plain.value().imagesApplied);
    EXPECT_EQ(report.value().imagesSkipped, plain.value().imagesSkipped);
    EXPECT_EQ(report.value().pagesRepaired, plain.value().pagesRepaired);
    EXPECT_TRUE(readBytes(plainData) == readBytes(dataPath));
}

// M-001-S5-jjoa
TEST(IndexRecovery, M_001_S5_jjoa_bplx_dataOnlyRedoSkipsIndexImagesUncounted) {
    TempDir dir;
    const std::string dataPath = (dir.path() / "store.db").string();
    const std::string indexPath = (dir.path() / "store.db.idx").string();
    const std::string walPath = (dir.path() / "store.db.wal").string();
    const MixedLog pages;
    createEmpty(dataPath);
    createEmpty(indexPath);
    writeLog(walPath, 1, pages.mixed());

    auto report = recoverDataOnly(dataPath, walPath);
    ASSERT_TRUE(report.ok()) << report.status().message();
    EXPECT_EQ(report.value().recordsScanned, 4u);
    EXPECT_EQ(report.value().imagesApplied, 3u);
    EXPECT_EQ(report.value().imagesSkipped, 0u);
    EXPECT_EQ(report.value().pagesRepaired, 0u);
    EXPECT_EQ(report.value().indexImagesApplied, 0u);
    EXPECT_EQ(report.value().indexImagesSkipped, 0u);
    EXPECT_EQ(report.value().indexPagesRepaired, 0u);
    EXPECT_TRUE(readBytes(dataPath) == pages.dataBytes());
    EXPECT_TRUE(readBytes(indexPath).empty());
}

// M-001-S5-jjoa
TEST(IndexRecovery, M_001_S5_jjoa_bplx_secondPassAppliesNothingAndSkipsEveryImage) {
    TempDir dir;
    const std::string dataPath = (dir.path() / "store.db").string();
    const std::string indexPath = (dir.path() / "store.db.idx").string();
    const std::string walPath = (dir.path() / "store.db.wal").string();
    const MixedLog pages;
    createEmpty(dataPath);
    createEmpty(indexPath);
    writeLog(walPath, 1, pages.mixed());

    auto first = recoverBoth(dataPath, indexPath, walPath);
    ASSERT_TRUE(first.ok()) << first.status().message();
    const Bytes dataAfterFirst = readBytes(dataPath);
    const Bytes indexAfterFirst = readBytes(indexPath);

    auto second = recoverBoth(dataPath, indexPath, walPath);
    ASSERT_TRUE(second.ok()) << second.status().message();
    EXPECT_EQ(second.value().recordsScanned, 4u);
    EXPECT_EQ(second.value().imagesApplied, 0u);
    EXPECT_EQ(second.value().imagesSkipped, 3u);
    EXPECT_EQ(second.value().pagesRepaired, 0u);
    EXPECT_EQ(second.value().indexImagesApplied, 0u);
    EXPECT_EQ(second.value().indexImagesSkipped, 4u);
    EXPECT_EQ(second.value().indexPagesRepaired, 0u);
    EXPECT_TRUE(readBytes(dataPath) == dataAfterFirst);
    EXPECT_TRUE(readBytes(indexPath) == indexAfterFirst);
    EXPECT_TRUE(readBytes(dataPath) == pages.dataBytes());
    EXPECT_TRUE(readBytes(indexPath) == pages.indexBytes());
}

// M-001-S9-jjoa
TEST(IndexRecovery, M_001_S9_jjoa_bplx_indexImageTwoPagesPastTheEndIsCorruption) {
    TempDir dir;
    const std::string dataPath = (dir.path() / "store.db").string();
    const std::string indexPath = (dir.path() / "store.db.idx").string();
    const std::string walPath = (dir.path() / "store.db.wal").string();
    createEmpty(dataPath);
    createEmpty(indexPath);
    // After record 500 the index file holds page 0, so page 1 would extend it
    // and page 2 leaves a gap.
    const PageId gapPage = kIndexPageFlag | 2;
    writeLog(walPath, 500,
             {{image(kIndexPageFlag | 0, 500, std::byte{0x31})},
              {image(0, 501, std::byte{0x32}), image(gapPage, 501, std::byte{0x33})}});

    auto report = recoverBoth(dataPath, indexPath, walPath);
    ASSERT_FALSE(report.ok());
    const Status& status = report.status();
    EXPECT_EQ(status.code(), StatusCode::Corruption) << status.message();
    EXPECT_NE(status.message().find(indexPath), std::string::npos) << status.message();
    EXPECT_NE(status.message().find("501"), std::string::npos) << status.message();
    EXPECT_NE(status.message().find(std::to_string(gapPage)), std::string::npos)
        << status.message();
}

}  // namespace
