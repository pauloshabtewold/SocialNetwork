#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "m10_support.h"
#include "storage/crc32.h"
#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"

namespace {

using graphstore::storage::BatchOp;
using graphstore::storage::ConstPageSpan;
using graphstore::storage::CrashPoint;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::initPage;
using graphstore::storage::kPageSize;
using graphstore::storage::Lsn;
using graphstore::storage::PageId;
using graphstore::storage::PageImage;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::pageLsn;
using graphstore::storage::sealChecksum;
using graphstore::storage::setPageLsn;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::storage::WriteAheadLog;
using graphstore::test::m10::fileBytes;
using graphstore::test::m10::rawRecords;
using graphstore::test::m10::readU32;
using graphstore::test::m10::readU64;
using graphstore::test::m10::ScratchDir;
using graphstore::test::m10::writeFileBytes;
using graphstore::test::m10::writeU32;
using graphstore::test::m10::writeU64;

using Bytes = std::vector<unsigned char>;
using Replayed = std::vector<std::pair<Lsn, std::vector<PageImage>>>;

// Log layout sizes: a 32-byte log header, then records of a 32-byte record
// header followed by images of an 8-byte page id and a 4096-byte page.
constexpr std::size_t kHeader = 32;
constexpr std::size_t kImage = 8 + 4096;
constexpr std::size_t kOneImageRecord = 32 + kImage;  // 4136

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::uint32_t crcOf(const Bytes& bytes, std::size_t from, std::size_t to) {
    return graphstore::storage::crc32(std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(bytes.data()) + from, to - from));
}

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

// A 32-byte log header written byte by byte: magic, version, page size,
// start LSN, reserved zero, CRC32 of the first 28 bytes.
Bytes logHeader(std::uint32_t version, Lsn start) {
    Bytes header(kHeader, 0);
    const std::string magic = "GRAPHWAL";
    for (std::size_t i = 0; i < magic.size(); ++i) {
        header[i] = static_cast<unsigned char>(magic[i]);
    }
    writeU32(header, 8, version);
    writeU32(header, 12, 4096);
    writeU64(header, 16, start);
    writeU32(header, 28, crcOf(header, 0, 28));
    return header;
}

// One record written byte by byte: CRC32 of [4, length), length, LSN, image
// count, flags at [20,24), zero up to 32, then each image id and page.
void appendRecord(Bytes& log, Lsn lsn, const std::vector<PageImage>& images,
                  std::uint32_t flags) {
    Bytes record(32 + images.size() * kImage, 0);
    writeU32(record, 4, static_cast<std::uint32_t>(record.size()));
    writeU64(record, 8, lsn);
    writeU32(record, 16, static_cast<std::uint32_t>(images.size()));
    writeU32(record, 20, flags);
    std::size_t at = 32;
    for (const PageImage& image : images) {
        writeU64(record, at, image.id);
        for (std::size_t i = 0; i < kPageSize; ++i) {
            record[at + 8 + i] = static_cast<unsigned char>(image.bytes[i]);
        }
        at += kImage;
    }
    writeU32(record, 0, crcOf(record, 4, record.size()));
    log.insert(log.end(), record.begin(), record.end());
}

Replayed replayAll(const WriteAheadLog& log, Status* status) {
    Replayed out;
    *status = log.replay([&](Lsn lsn, std::span<const PageImage> images) {
        out.emplace_back(lsn, std::vector<PageImage>(images.begin(), images.end()));
        return Status::okStatus();
    });
    return out;
}

bool sameImages(const std::vector<PageImage>& a, const std::vector<PageImage>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].bytes != b[i].bytes) {
            return false;
        }
    }
    return true;
}

// A fresh log at path starting at 100 with one closed one-image record at
// LSN 100, flushed; the log is returned open.
WriteAheadLog freshLogWithOneClosedRecord(const std::string& path, std::mt19937& rng) {
    const Status fresh = WriteAheadLog::writeFresh(path, 100);
    EXPECT_TRUE(fresh.ok()) << fresh.message();
    auto opened = WriteAheadLog::open(path);
    EXPECT_TRUE(opened.ok()) << opened.status().message();
    WriteAheadLog log = std::move(opened).value();
    const std::vector<PageImage> closed{makeImage(1, 100, rng)};
    auto lsn = log.append(closed);
    EXPECT_TRUE(lsn.ok()) << lsn.status().message();
    EXPECT_TRUE(log.flushTo(100).ok());
    return log;
}

// A name long enough that two user records never share a page (each record
// is over half the record space of a page), so each user of a batch writes a
// page of its own.
std::string pageSizedName(std::uint64_t id) {
    return "user " + std::to_string(id) + " " + std::string(2500, 'n');
}

std::vector<BatchOp> addUserOps(std::uint64_t firstId, std::uint64_t count) {
    std::vector<BatchOp> ops;
    for (std::uint64_t id = firstId; id < firstId + count; ++id) {
        ops.push_back(BatchOp{BatchOp::AddUser, UserRow{id, pageSizedName(id), 1990, 12345, {}},
                              0, 0});
    }
    return ops;
}

std::unique_ptr<DurableStore> mustOpen(const std::string& path, DurableOptions options = {}) {
    auto opened = DurableStore::open(path, options);
    if (!opened.ok()) {
        ADD_FAILURE() << "DurableStore::open(" << path << "): " << opened.status().message();
        return nullptr;
    }
    return std::move(opened).value();
}

// M-002-S4-dpvz edge: a group whose first record is synced and whose closing
// record never reached the log is cut at open (groupRecordsCut 1), and the
// next append reuses the first cut LSN.
TEST(WalGroup, UnclosedGroupCutAndLsnReused_M_002_S4_dpvz) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb.wal").string();
    std::mt19937 rng(4004);
    {
        WriteAheadLog log = freshLogWithOneClosedRecord(path, rng);
        const std::vector<PageImage> first{makeImage(2, 101, rng)};
        auto lsn = log.append(first, true);
        ASSERT_TRUE(lsn.ok()) << lsn.status().message();
        ASSERT_EQ(lsn.value(), 101u);
        ASSERT_TRUE(log.flushTo(101).ok());
    }
    const Bytes written = fileBytes(path);
    ASSERT_EQ(written.size(), kHeader + 2 * kOneImageRecord);
    EXPECT_EQ(readU32(written, 8), 2u) << "log format version";
    EXPECT_EQ(readU32(written, kHeader + 20), 0u) << "flags of the closed record";
    EXPECT_EQ(readU32(written, kHeader + kOneImageRecord + 20), 1u)
        << "flags of the first record of the open group";

    auto reopened = WriteAheadLog::open(path);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    WriteAheadLog log = std::move(reopened).value();
    EXPECT_EQ(log.groupRecordsCut(), 1u);
    EXPECT_EQ(log.recordCount(), 1u);
    EXPECT_EQ(log.lastClosedLsn(), 100u);
    EXPECT_EQ(log.nextLsn(), 101u);
    EXPECT_EQ(std::filesystem::file_size(path), kHeader + kOneImageRecord);
    Status replayed = Status::okStatus();
    const Replayed records = replayAll(log, &replayed);
    ASSERT_TRUE(replayed.ok()) << replayed.message();
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].first, 100u);

    const std::vector<PageImage> next{makeImage(3, 101, rng)};
    auto lsn = log.append(next);
    ASSERT_TRUE(lsn.ok()) << lsn.status().message();
    EXPECT_EQ(lsn.value(), 101u);
}

// M-002-S4-dpvz edge: a 3-record group whose closing record is torn replays
// no record of the group: the torn record is cut, then the two records
// before it are cut as an unclosed group.
TEST(WalGroup, GroupWithTornClosingRecordReplaysNothing_M_002_S4_dpvz) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb.wal").string();
    std::mt19937 rng(4005);
    {
        WriteAheadLog log = freshLogWithOneClosedRecord(path, rng);
        for (Lsn at = 101; at <= 103; ++at) {
            const std::vector<PageImage> images{makeImage(at, at, rng)};
            auto lsn = log.append(images, at < 103);
            ASSERT_TRUE(lsn.ok()) << lsn.status().message();
            ASSERT_EQ(lsn.value(), at);
            ASSERT_TRUE(log.flushTo(at).ok());
        }
    }
    const std::size_t end = kHeader + 4 * kOneImageRecord;
    ASSERT_EQ(std::filesystem::file_size(path), end);
    // The closing record cut at half its length, 4136 / 2 = 2068 bytes.
    std::filesystem::resize_file(path, end - 2068);

    auto reopened = WriteAheadLog::open(path);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    const WriteAheadLog& log = reopened.value();
    EXPECT_EQ(log.recordsCut(), 1u);
    EXPECT_EQ(log.tornBytesCut(), 2068u);
    EXPECT_EQ(log.groupRecordsCut(), 2u);
    EXPECT_EQ(log.recordCount(), 1u);
    EXPECT_EQ(log.nextLsn(), 101u);
    EXPECT_EQ(std::filesystem::file_size(path), kHeader + kOneImageRecord);
    Status replayed = Status::okStatus();
    const Replayed records = replayAll(log, &replayed);
    ASSERT_TRUE(replayed.ok()) << replayed.message();
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].first, 100u);
}

// M-002-S4-dpvz edge: a 3-record applyBatch stopped at CrashPoint
// TxnAfterFirstRecordSync reopens with none of the batch applied,
// groupRecordsCut 1, and the next change reuses the first cut LSN.
TEST(WalGroup, CrashAfterFirstRecordSyncAppliesNone_M_002_S4_dpvz) {
    ScratchDir dir;
    const std::vector<BatchOp> ops = addUserOps(2, 55);
    const UserRow first{0, "Ann Lee", 1990, 12345, {}};
    const UserRow second{1, "Bo Rand", 1985, 54321, {}};

    // The same batch on an identical store without a crash point spans 3
    // records.
    {
        const std::string control = (dir.path() / "control.gsdb").string();
        auto store = mustOpen(control);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->addUser(first).ok());
        ASSERT_TRUE(store->addUser(second).ok());
        const Status applied = store->applyBatch(ops);
        ASSERT_TRUE(applied.ok()) << applied.message();
        ASSERT_EQ(store->lastBatch().records, 3u);
    }

    const std::string path = (dir.path() / "store.gsdb").string();
    {
        DurableOptions options;
        options.crashPoint = CrashPoint::TxnAfterFirstRecordSync;
        auto store = mustOpen(path, options);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->addUser(first).ok());
        ASSERT_TRUE(store->addUser(second).ok());
        const Status applied = store->applyBatch(ops);
        ASSERT_FALSE(applied.ok());
        EXPECT_EQ(applied.code(), StatusCode::IoError);
        EXPECT_TRUE(contains(applied.message(), "simulated crash at TxnAfterFirstRecordSync"))
            << applied.message();
    }

    // The raw log: the two closed single-user records, then the first
    // record of the batch with flag bit 0 set and nothing after it.
    const Bytes log = fileBytes(walPathFor(path));
    const auto records = rawRecords(log);
    ASSERT_EQ(records.size(), 3u);
    EXPECT_EQ(records[0].flags, 0u);
    EXPECT_EQ(records[1].flags, 0u);
    EXPECT_EQ(records[2].flags, 1u);
    EXPECT_EQ(records[2].offset + records[2].length, log.size());
    const Lsn firstCut = records[2].lsn;
    EXPECT_EQ(firstCut, records[1].lsn + 1);

    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        EXPECT_EQ(store->lastRecovery().groupRecordsCut, 1u);
        EXPECT_EQ(store->userCount(), 2u);
        auto rows = store->readAll();
        ASSERT_TRUE(rows.ok()) << rows.status().message();
        ASSERT_EQ(rows.value().size(), 2u);
        EXPECT_EQ(rows.value()[0].name, "Ann Lee");
        EXPECT_EQ(rows.value()[1].name, "Bo Rand");
        const Status added = store->addUser({2, "Cy Dove", 1991, 11111, {}});
        ASSERT_TRUE(added.ok()) << added.message();
        ASSERT_TRUE(store->close().ok());
    }
    // Every change writes the data meta page 0, so after the checkpoint of
    // close its page LSN is the LSN of the record of the next change.
    const Bytes data = fileBytes(path);
    ASSERT_GE(data.size(), kPageSize);
    EXPECT_EQ(pageLsn(ConstPageSpan(reinterpret_cast<const std::byte*>(data.data()), kPageSize)),
              firstCut);
}

// M-002-S5-dpvz edge: a version 1 log built byte by byte opens and replays
// its records, each a closed group; writeFresh writes version 2.
TEST(WalGroup, VersionOneLogReplays_M_002_S5_dpvz) {
    ScratchDir dir;
    const std::string path = (dir.path() / "v1.wal").string();
    std::mt19937 rng(5005);
    const std::vector<std::vector<PageImage>> images{
        {makeImage(1, 7, rng)},
        {makeImage(2, 8, rng), makeImage(3, 8, rng)},
        {makeImage(1, 9, rng)},
    };
    Bytes log = logHeader(1, 7);
    for (std::size_t i = 0; i < images.size(); ++i) {
        appendRecord(log, 7 + i, images[i], 0);
    }
    writeFileBytes(path, log);

    auto opened = WriteAheadLog::open(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    const WriteAheadLog& wal = opened.value();
    EXPECT_EQ(wal.startLsn(), 7u);
    EXPECT_EQ(wal.recordCount(), 3u);
    EXPECT_EQ(wal.nextLsn(), 10u);
    EXPECT_EQ(wal.lastClosedLsn(), 9u);
    EXPECT_EQ(wal.groupRecordsCut(), 0u);
    Status replayed = Status::okStatus();
    const Replayed records = replayAll(wal, &replayed);
    ASSERT_TRUE(replayed.ok()) << replayed.message();
    ASSERT_EQ(records.size(), 3u);
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_EQ(records[i].first, 7 + i);
        EXPECT_TRUE(sameImages(records[i].second, images[i])) << "record " << i;
    }
    EXPECT_EQ(fileBytes(path), log);

    const std::string fresh = (dir.path() / "fresh.wal").string();
    ASSERT_TRUE(WriteAheadLog::writeFresh(fresh, 1).ok());
    const Bytes header = fileBytes(fresh);
    ASSERT_EQ(header.size(), kHeader);
    EXPECT_EQ(readU32(header, 8), 2u);
}

// M-002-S5-dpvz edge: a version 2 log built byte by byte opens with its
// group intact; a header naming version 3 is UnsupportedFormat naming the
// path.
TEST(WalGroup, VersionTwoOpensAndVersionThreeUnsupported_M_002_S5_dpvz) {
    ScratchDir dir;
    std::mt19937 rng(5006);

    const std::string v2 = (dir.path() / "v2.wal").string();
    Bytes log = logHeader(2, 20);
    appendRecord(log, 20, {makeImage(1, 20, rng)}, 1);
    appendRecord(log, 21, {makeImage(2, 21, rng)}, 0);
    writeFileBytes(v2, log);
    auto opened = WriteAheadLog::open(v2);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    EXPECT_EQ(opened.value().recordCount(), 2u);
    EXPECT_EQ(opened.value().groupRecordsCut(), 0u);
    EXPECT_EQ(opened.value().lastClosedLsn(), 21u);
    EXPECT_EQ(opened.value().nextLsn(), 22u);

    const std::string v3 = (dir.path() / "v3.wal").string();
    Bytes later = logHeader(3, 20);
    appendRecord(later, 20, {makeImage(1, 20, rng)}, 0);
    writeFileBytes(v3, later);
    auto refused = WriteAheadLog::open(v3);
    ASSERT_FALSE(refused.ok());
    EXPECT_EQ(refused.status().code(), StatusCode::UnsupportedFormat);
    EXPECT_TRUE(contains(refused.status().message(), v3)) << refused.status().message();
    EXPECT_EQ(fileBytes(v3), later);
}

// M-002-S5-dpvz edge: a version 2 record with a flag bit other than bit 0
// set, under a valid CRC32, is Corruption naming the record's offset, and
// the log file is left unchanged.
TEST(WalGroup, UnknownFlagBitIsCorruption_M_002_S5_dpvz) {
    ScratchDir dir;
    const std::string path = (dir.path() / "flags.wal").string();
    for (const std::uint32_t flags : {2u, 3u, 0x80000000u}) {
        std::mt19937 rng(5007);
        Bytes log = logHeader(2, 1);
        appendRecord(log, 1, {makeImage(1, 1, rng)}, 0);
        // The second record starts at 32 + 4136 = 4168.
        appendRecord(log, 2, {makeImage(2, 2, rng)}, flags);
        appendRecord(log, 3, {makeImage(3, 3, rng)}, 0);
        writeFileBytes(path, log);
        auto opened = WriteAheadLog::open(path);
        ASSERT_FALSE(opened.ok()) << "flags " << flags;
        EXPECT_EQ(opened.status().code(), StatusCode::Corruption) << "flags " << flags;
        const std::string& message = opened.status().message();
        EXPECT_TRUE(contains(message, path)) << message;
        EXPECT_TRUE(contains(message, "4168")) << message;
        EXPECT_EQ(fileBytes(path), log) << "flags " << flags;
    }
}

}  // namespace
