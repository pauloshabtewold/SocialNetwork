#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "m11_support.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/wal.h"

namespace {

using graphstore::storage::initPage;
using graphstore::storage::kPageSize;
using graphstore::storage::Lsn;
using graphstore::storage::PageId;
using graphstore::storage::PageImage;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::sealChecksum;
using graphstore::storage::setPageLsn;
using graphstore::storage::StatusCode;
using graphstore::storage::WriteAheadLog;
using graphstore::test::m11::fileBytes;
using graphstore::test::m11::rawRecords;
using graphstore::test::m11::ScratchDir;

// Log layout sizes: a 32-byte log header, then records of a 32-byte record
// header followed by images of an 8-byte page id and a 4096-byte page.
constexpr std::size_t kHeader = 32;
constexpr std::size_t kOneImageRecord = 32 + 8 + 4096;  // 4136
constexpr std::size_t kNoLimit = std::size_t{1} << 30;

// A sealed page image of id with seeded body bytes and page LSN lsn.
PageImage makeImage(PageId id, Lsn lsn, std::mt19937& rng) {
    PageImage image{id, {}};
    PageSpan span(image.bytes);
    initPage(span, id, PageType::UserRecords);
    for (std::size_t i = 32; i < kPageSize; ++i) {
        image.bytes[i] = static_cast<std::byte>(rng() & 0xFF);
    }
    setPageLsn(span, lsn);
    sealChecksum(span);
    return image;
}

std::vector<Lsn> lsnsOf(const std::string& shipped) {
    std::vector<Lsn> lsns;
    for (const auto& record : rawRecords(shipped, 0)) {
        lsns.push_back(record.lsn);
    }
    return lsns;
}

// A log starting at LSN 100 holding one-image records 100 (closed), 101
// (more), 102 (closed) flushed through 102, then 103 (more) appended and not
// flushed: closed groups {100} and {101, 102} are durable, group {103, ...}
// is still open.
class ReplLog : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = (dir_.path() / "store.gsdb.wal").string();
        ASSERT_TRUE(WriteAheadLog::writeFresh(path_, 100).ok());
        auto opened = WriteAheadLog::open(path_);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        log_ = std::make_unique<WriteAheadLog>(std::move(opened).value());
        appendOne(100, false);
        appendOne(101, true);
        appendOne(102, false);
        ASSERT_TRUE(log_->flushTo(102).ok());
        appendOne(103, true);
    }

    void appendOne(Lsn expected, bool more) {
        const std::vector<PageImage> images{makeImage(1, expected, rng_)};
        auto appended = log_->append(images, more);
        ASSERT_TRUE(appended.ok()) << appended.status().message();
        ASSERT_EQ(appended.value(), expected);
    }

    // The bytes of the file from the start of record lsn (one-image
    // records from LSN 100) for count records.
    std::string fileRecords(Lsn lsn, std::size_t count) const {
        const std::string bytes = fileBytes(path_);
        const std::size_t from = kHeader + static_cast<std::size_t>(lsn - 100) * kOneImageRecord;
        return bytes.substr(from, count * kOneImageRecord);
    }

    ScratchDir dir_;
    std::string path_;
    std::mt19937 rng_{11};
    std::unique_ptr<WriteAheadLog> log_;
};

// M-003-S3-dpvz edge: readShippable returns only closed groups up to the
// durable LSN, as the raw record bytes of the log file.
TEST_F(ReplLog, ShipsClosedGroupsUpToDurableLsn_M_003_S3_dpvz) {
    auto first = log_->readShippable(100, kNoLimit);
    ASSERT_TRUE(first.ok()) << first.status().message();
    EXPECT_FALSE(first.value().needSnapshot);
    EXPECT_EQ(first.value().bytes.size(), 12408u);
    EXPECT_EQ(lsnsOf(first.value().bytes), (std::vector<Lsn>{100, 101, 102}));
    EXPECT_EQ(first.value().bytes, fileRecords(100, 3));
    EXPECT_EQ(first.value().next, 103u);
    EXPECT_EQ(first.value().last, 102u);

    // Record 104 closes group {103, 104} but is not durable yet.
    appendOne(104, false);
    auto notDurable = log_->readShippable(100, kNoLimit);
    ASSERT_TRUE(notDurable.ok()) << notDurable.status().message();
    EXPECT_EQ(lsnsOf(notDurable.value().bytes), (std::vector<Lsn>{100, 101, 102}));
    EXPECT_EQ(notDurable.value().last, 102u);

    ASSERT_TRUE(log_->flushTo(104).ok());
    auto rest = log_->readShippable(103, kNoLimit);
    ASSERT_TRUE(rest.ok()) << rest.status().message();
    EXPECT_FALSE(rest.value().needSnapshot);
    EXPECT_EQ(rest.value().bytes.size(), 8272u);
    EXPECT_EQ(lsnsOf(rest.value().bytes), (std::vector<Lsn>{103, 104}));
    EXPECT_EQ(rest.value().bytes, fileRecords(103, 2));
    EXPECT_EQ(rest.value().next, 105u);
    EXPECT_EQ(rest.value().last, 104u);

    auto atEnd = log_->readShippable(105, kNoLimit);
    ASSERT_TRUE(atEnd.ok()) << atEnd.status().message();
    EXPECT_FALSE(atEnd.value().needSnapshot);
    EXPECT_TRUE(atEnd.value().bytes.empty());
}

// M-003-S3-dpvz edge: maxBytes stops at a group end but always returns at
// least one whole group.
TEST_F(ReplLog, MaxBytesStopsAtGroupEnd_M_003_S3_dpvz) {
    auto one = log_->readShippable(100, 1);
    ASSERT_TRUE(one.ok()) << one.status().message();
    EXPECT_EQ(lsnsOf(one.value().bytes), (std::vector<Lsn>{100}));
    EXPECT_EQ(one.value().next, 101u);
    EXPECT_EQ(one.value().last, 100u);

    auto group = log_->readShippable(101, 1);
    ASSERT_TRUE(group.ok()) << group.status().message();
    EXPECT_EQ(lsnsOf(group.value().bytes), (std::vector<Lsn>{101, 102}));
    EXPECT_EQ(group.value().bytes.size(), 8272u);
    EXPECT_EQ(group.value().next, 103u);
    EXPECT_EQ(group.value().last, 102u);
}

// M-003-S3-dpvz edge: a from LSN below the log start reports needSnapshot;
// one above nextLsn is InvalidArgument.
TEST_F(ReplLog, BelowStartNeedsSnapshotAboveNextIsInvalid_M_003_S3_dpvz) {
    auto below = log_->readShippable(99, kNoLimit);
    ASSERT_TRUE(below.ok()) << below.status().message();
    EXPECT_TRUE(below.value().needSnapshot);
    EXPECT_TRUE(below.value().bytes.empty());

    // nextLsn is 104: record 103 was appended.
    auto above = log_->readShippable(105, kNoLimit);
    ASSERT_FALSE(above.ok());
    EXPECT_EQ(above.status().code(), StatusCode::InvalidArgument) << above.status().message();
}

}  // namespace
