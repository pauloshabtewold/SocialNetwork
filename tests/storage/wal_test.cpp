#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "storage/page.h"
#include "storage/status.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"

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
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::WriteAheadLog;
using graphstore::test::TempDir;

// Log layout sizes from the spec: a 32-byte log header, then records of a
// 32-byte record header followed by images of an 8-byte page id and a page.
constexpr std::uint64_t kHeader = 32;
constexpr std::uint64_t kRecordHeader = 32;
constexpr std::uint64_t kImage = 8 + 4096;
constexpr std::uint64_t kOneImageRecord = kRecordHeader + kImage;  // 4136

constexpr auto kFifoWait = std::chrono::seconds(5);

using Record = std::vector<PageImage>;
using Replayed = std::vector<std::pair<Lsn, Record>>;

std::vector<char> fileBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeBytes(const std::string& path, const std::vector<char>& bytes, std::size_t length) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(length));
}

void appendBytes(const std::string& path, const char* bytes, std::size_t length) {
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out.write(bytes, static_cast<std::streamsize>(length));
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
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

Record makeRecord(std::size_t images, Lsn lsn, std::mt19937& rng) {
    Record record;
    for (std::size_t i = 0; i < images; ++i) {
        record.push_back(makeImage(rng() % 10000, lsn, rng));
    }
    return record;
}

bool sameRecord(const Record& a, const Record& b) {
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

Replayed replayAll(const WriteAheadLog& log, Status* status) {
    Replayed out;
    *status = log.replay([&](Lsn lsn, std::span<const PageImage> images) {
        out.emplace_back(lsn, Record(images.begin(), images.end()));
        return Status::okStatus();
    });
    return out;
}

// Writes a fresh log at path starting at start and appends one-image records
// with LSNs start, start+1, ...; the log is flushed and closed on return.
void writeOneImageLog(const std::string& path, Lsn start, std::size_t records,
                      std::uint32_t seed) {
    const Status fresh = WriteAheadLog::writeFresh(path, start);
    ASSERT_TRUE(fresh.ok()) << fresh.message();
    auto opened = WriteAheadLog::open(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    WriteAheadLog log = std::move(opened).value();
    std::mt19937 rng(seed);
    for (std::size_t i = 0; i < records; ++i) {
        const Record record = makeRecord(1, start + i, rng);
        auto lsn = log.append(record);
        ASSERT_TRUE(lsn.ok()) << lsn.status().message();
        ASSERT_EQ(lsn.value(), start + i);
    }
    const Status flushed = log.flushTo(start + records - 1);
    ASSERT_TRUE(flushed.ok()) << flushed.message();
}

// Runs call on another thread. When it is still blocked after kFifoWait, a
// writer opens and closes the FIFO so a reader stuck in open(2) returns and
// the test can fail instead of hanging.
template <typename Call>
bool finishesWithoutBlocking(const std::string& fifo, Call call) {
    auto done = std::async(std::launch::async, std::move(call));
    if (done.wait_for(kFifoWait) == std::future_status::ready) {
        done.get();
        return true;
    }
    const int writer = ::open(fifo.c_str(), O_WRONLY | O_NONBLOCK);
    if (writer >= 0) {
        ::close(writer);
    }
    done.wait();
    return false;
}

TEST(WriteAheadLog, M_001_S9_rzxd_fiftySeededRecordsReopenInOrderWithConsecutiveLsns) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb.wal").string();
    const Lsn start = 1000;
    std::mt19937 rng(9009);
    std::vector<Record> written;
    std::uint64_t expectedEnd = kHeader;
    {
        const Status fresh = WriteAheadLog::writeFresh(path, start);
        ASSERT_TRUE(fresh.ok()) << fresh.message();
        auto opened = WriteAheadLog::open(path);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        WriteAheadLog log = std::move(opened).value();
        EXPECT_EQ(log.startLsn(), start);
        EXPECT_EQ(log.nextLsn(), start);
        for (std::size_t i = 0; i < 50; ++i) {
            const std::size_t count = 1 + rng() % 8;
            written.push_back(makeRecord(count, start + i, rng));
            expectedEnd += kRecordHeader + count * kImage;
            auto lsn = log.append(written.back());
            ASSERT_TRUE(lsn.ok()) << lsn.status().message();
            EXPECT_EQ(lsn.value(), start + i);
        }
        EXPECT_EQ(log.nextLsn(), start + 50);
        const Status flushed = log.flushTo(start + 49);
        ASSERT_TRUE(flushed.ok()) << flushed.message();
        EXPECT_EQ(log.durableLsn(), start + 49);
    }
    EXPECT_EQ(std::filesystem::file_size(path), expectedEnd);

    auto reopened = WriteAheadLog::open(path);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    const WriteAheadLog& log = reopened.value();
    EXPECT_EQ(log.startLsn(), start);
    EXPECT_EQ(log.nextLsn(), start + 50);
    EXPECT_EQ(log.durableLsn(), start + 49);
    EXPECT_EQ(log.recordCount(), 50u);
    EXPECT_EQ(log.cutOffset(), expectedEnd);
    EXPECT_EQ(log.tornBytesCut(), 0u);
    EXPECT_EQ(log.recordsCut(), 0u);

    Status replayed = Status::okStatus();
    const Replayed records = replayAll(log, &replayed);
    ASSERT_TRUE(replayed.ok()) << replayed.message();
    ASSERT_EQ(records.size(), 50u);
    for (std::size_t i = 0; i < 50; ++i) {
        EXPECT_EQ(records[i].first, start + i);
        EXPECT_TRUE(sameRecord(records[i].second, written[i])) << "record " << i;
    }
}

TEST(WriteAheadLog, M_001_S10_rzxd_cutOrFlippedLastRecordReopensWithFortyNineRecords) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb.wal").string();
    const Lsn start = 500;
    writeOneImageLog(path, start, 50, 1010);
    if (HasFatalFailure()) {
        return;
    }
    const std::vector<char> full = fileBytes(path);
    const std::uint64_t end49 = kHeader + 49 * kOneImageRecord;  // 202696
    ASSERT_EQ(full.size(), end49 + kOneImageRecord);

    std::mt19937 rng(1011);
    // Reopen after every cut length inside the last record.
    writeBytes(path, full, end49);
    for (std::uint64_t cut = 1; cut < kOneImageRecord; ++cut) {
        std::filesystem::resize_file(path, end49);
        appendBytes(path, full.data() + end49, cut);
        auto opened = WriteAheadLog::open(path);
        ASSERT_TRUE(opened.ok()) << "cut " << cut << ": " << opened.status().message();
        WriteAheadLog log = std::move(opened).value();
        ASSERT_EQ(log.recordCount(), 49u) << "cut " << cut;
        ASSERT_EQ(log.nextLsn(), start + 49) << "cut " << cut;
        ASSERT_EQ(std::filesystem::file_size(path), end49) << "cut " << cut;
        ASSERT_EQ(log.cutOffset(), end49) << "cut " << cut;
        ASSERT_EQ(log.tornBytesCut(), cut) << "cut " << cut;
        ASSERT_EQ(log.recordsCut(), 1u) << "cut " << cut;
        const Record next = makeRecord(1, start + 49, rng);
        auto lsn = log.append(next);
        ASSERT_TRUE(lsn.ok()) << "cut " << cut << ": " << lsn.status().message();
        ASSERT_EQ(lsn.value(), start + 49) << "cut " << cut;
    }

    // One flipped byte anywhere in the record header or in the image.
    std::vector<std::uint64_t> flips;
    for (std::uint64_t i = 0; i < kRecordHeader; ++i) {
        flips.push_back(i);
    }
    for (std::uint64_t i : {32u, 39u, 40u, 2000u, 4135u}) {
        flips.push_back(i);
    }
    for (std::uint64_t at : flips) {
        std::vector<char> damaged = full;
        damaged[end49 + at] = static_cast<char>(damaged[end49 + at] ^ 0x01);
        writeBytes(path, damaged, damaged.size());
        auto opened = WriteAheadLog::open(path);
        ASSERT_TRUE(opened.ok()) << "flip " << at << ": " << opened.status().message();
        WriteAheadLog log = std::move(opened).value();
        EXPECT_EQ(log.recordCount(), 49u) << "flip " << at;
        EXPECT_EQ(std::filesystem::file_size(path), end49) << "flip " << at;
        const Record next = makeRecord(1, start + 49, rng);
        auto lsn = log.append(next);
        ASSERT_TRUE(lsn.ok()) << "flip " << at << ": " << lsn.status().message();
        EXPECT_EQ(lsn.value(), start + 49) << "flip " << at;
    }
}

TEST(WriteAheadLog, M_001_S11_rzxd_validChecksumWithNonConsecutiveLsnEndsTheLog) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb.wal").string();
    const std::string donor = (dir.path() / "donor.wal").string();
    const Lsn start = 1;
    writeOneImageLog(path, start, 49, 1111);
    if (HasFatalFailure()) {
        return;
    }
    // A record whose checksum is valid but whose LSN is start + 60: written by
    // a second log that starts there, then copied after record 49.
    writeOneImageLog(donor, start + 60, 1, 1112);
    if (HasFatalFailure()) {
        return;
    }
    const std::vector<char> donorBytes = fileBytes(donor);
    ASSERT_EQ(donorBytes.size(), kHeader + kOneImageRecord);
    appendBytes(path, donorBytes.data() + kHeader, kOneImageRecord);

    auto opened = WriteAheadLog::open(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    const WriteAheadLog& log = opened.value();
    EXPECT_EQ(log.recordCount(), 49u);
    EXPECT_EQ(log.nextLsn(), start + 49);
    Status replayed = Status::okStatus();
    const Replayed records = replayAll(log, &replayed);
    ASSERT_TRUE(replayed.ok()) << replayed.message();
    ASSERT_EQ(records.size(), 49u);
    EXPECT_EQ(records.back().first, start + 48);
}

TEST(WriteAheadLog, M_001_S12_rzxd_damagedHeaderWrongMagicSymlinkAndFifoAreRefused) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb.wal").string();
    writeOneImageLog(path, 1, 1, 1212);
    if (HasFatalFailure()) {
        return;
    }
    const std::vector<char> good = fileBytes(path);
    ASSERT_GE(good.size(), kHeader);
    const std::string head(good.begin(), good.begin() + kHeader);
    const std::size_t magicAt = head.find("GRAPHWAL");
    ASSERT_NE(magicAt, std::string::npos) << "the header holds no GRAPHWAL magic";

    for (std::size_t i = 0; i < kHeader; ++i) {
        if (i >= magicAt && i < magicAt + 8) {
            continue;
        }
        std::vector<char> damaged = good;
        damaged[i] = static_cast<char>(damaged[i] ^ 0x01);
        writeBytes(path, damaged, damaged.size());
        auto opened = WriteAheadLog::open(path);
        ASSERT_FALSE(opened.ok()) << "header byte " << i;
        EXPECT_EQ(opened.status().code(), StatusCode::Corruption) << "header byte " << i;
        EXPECT_TRUE(contains(opened.status().message(), path))
            << "header byte " << i << ": " << opened.status().message();
    }

    std::vector<char> wrongMagic = good;
    const std::string other = "NOTAWAL!";
    for (std::size_t i = 0; i < 8; ++i) {
        wrongMagic[magicAt + i] = other[i];
    }
    writeBytes(path, wrongMagic, wrongMagic.size());
    auto notLog = WriteAheadLog::open(path);
    ASSERT_FALSE(notLog.ok());
    EXPECT_EQ(notLog.status().code(), StatusCode::NotAGraphStoreFile);

    writeBytes(path, good, good.size());
    const std::string link = (dir.path() / "link.wal").string();
    std::filesystem::create_symlink(path, link);
    auto viaLink = WriteAheadLog::open(link);
    ASSERT_FALSE(viaLink.ok());
    EXPECT_EQ(viaLink.status().code(), StatusCode::IoError);
    EXPECT_EQ(fileBytes(path), good);

    const std::string fifo = (dir.path() / "fifo.wal").string();
    ASSERT_EQ(::mkfifo(fifo.c_str(), 0600), 0);
    std::optional<StatusCode> fifoCode;
    const bool finished = finishesWithoutBlocking(fifo, [&] {
        auto opened = WriteAheadLog::open(fifo);
        fifoCode = opened.status().code();
    });
    EXPECT_TRUE(finished) << "open blocked on a FIFO";
    ASSERT_TRUE(fifoCode.has_value());
    EXPECT_EQ(*fifoCode, StatusCode::IoError);
}

TEST(WriteAheadLog, M_001_S16_rzxd_damagedEarlierRecordIsCorruptionAndTornLastRecordIsCut) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb.wal").string();
    writeOneImageLog(path, 1, 50, 1616);
    if (HasFatalFailure()) {
        return;
    }
    const std::vector<char> full = fileBytes(path);
    ASSERT_EQ(full.size(), 206832u);  // 32 + 50 * 4136

    // Record 25 starts at 32 + 24 * 4136 = 99296; 107536 bytes follow it,
    // more than one record of 8 images.
    {
        std::vector<char> damaged = full;
        damaged[99296 + 32 + 8 + 2000] = static_cast<char>(damaged[99296 + 32 + 8 + 2000] ^ 0x01);
        writeBytes(path, damaged, damaged.size());
        auto opened = WriteAheadLog::open(path);
        ASSERT_FALSE(opened.ok());
        EXPECT_EQ(opened.status().code(), StatusCode::Corruption);
        const std::string& message = opened.status().message();
        EXPECT_TRUE(contains(message, path)) << message;
        EXPECT_TRUE(contains(message, "99296")) << message;
        EXPECT_TRUE(contains(message, "107536")) << message;
        EXPECT_EQ(fileBytes(path), damaged);
    }

    // Record 49 starts at 32 + 48 * 4136 = 198560; 8272 bytes follow it and
    // hold record 50, LSN 50, at 32 + 49 * 4136 = 202696.
    {
        std::vector<char> damaged = full;
        damaged[198560 + 32 + 8 + 2000] =
            static_cast<char>(damaged[198560 + 32 + 8 + 2000] ^ 0x01);
        writeBytes(path, damaged, damaged.size());
        auto opened = WriteAheadLog::open(path);
        ASSERT_FALSE(opened.ok());
        EXPECT_EQ(opened.status().code(), StatusCode::Corruption);
        const std::string& message = opened.status().message();
        EXPECT_TRUE(contains(message, path)) << message;
        EXPECT_TRUE(contains(message, "198560")) << message;
        EXPECT_TRUE(contains(message, "8272")) << message;
        EXPECT_TRUE(contains(message, "LSN 50")) << message;
        EXPECT_TRUE(contains(message, "202696")) << message;
        EXPECT_EQ(fileBytes(path), damaged);
    }

    // The last record cut at half its length, 4136 / 2 = 2068 bytes.
    {
        writeBytes(path, full, 202696 + 2068);
        auto opened = WriteAheadLog::open(path);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        const WriteAheadLog& log = opened.value();
        EXPECT_EQ(log.recordCount(), 49u);
        EXPECT_EQ(log.cutOffset(), 202696u);
        EXPECT_EQ(log.tornBytesCut(), 2068u);
        EXPECT_EQ(log.recordsCut(), 1u);
        EXPECT_EQ(std::filesystem::file_size(path), 202696u);
    }
}

}  // namespace
