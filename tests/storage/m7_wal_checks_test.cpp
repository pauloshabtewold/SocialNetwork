#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <utility>
#include <vector>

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
using graphstore::storage::putU32;
using graphstore::storage::putU64;
using graphstore::storage::sealChecksum;
using graphstore::storage::setPageLsn;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::WriteAheadLog;
using graphstore::test::TempDir;

// Log layout from wal.h: a 32-byte header, then records of a 32-byte header
// (CRC32 of [4, length), length u32, LSN u64, image count u32, 12 reserved
// bytes) and images of an 8-byte page id and a page.
constexpr std::size_t kHeader = 32;
constexpr std::size_t kRecordHeader = 32;
constexpr std::size_t kOneImageRecord = kRecordHeader + 8 + kPageSize;

// Bitwise IEEE CRC32, independent of storage/crc32.
std::uint32_t referenceCrc32(std::span<const std::byte> data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::byte b : data) {
        crc ^= static_cast<std::uint32_t>(b);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1u) != 0 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

PageImage sealedImage(PageId id, Lsn lsn, std::uint8_t fill) {
    PageImage image{id, {}};
    PageSpan span(image.bytes);
    initPage(span, id, PageType::UserRecords);
    for (std::size_t i = 32; i < kPageSize; ++i) {
        image.bytes[i] = static_cast<std::byte>(fill + i);
    }
    setPageLsn(span, lsn);
    sealChecksum(span);
    return image;
}

std::vector<char> fileBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void overwriteAt(const std::string& path, std::size_t offset, const char* bytes,
                 std::size_t count) {
    std::fstream io(path, std::ios::binary | std::ios::in | std::ios::out);
    io.seekp(static_cast<std::streamoff>(offset));
    io.write(bytes, static_cast<std::streamsize>(count));
}

void appendBytes(const std::string& path, const std::vector<std::byte>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

// M-002-S8-pnvy
TEST(M7_WalChecks, M_002_S8_pnvy_recordChangedAfterOpenFailsReplay) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb.wal").string();
    ASSERT_TRUE(WriteAheadLog::writeFresh(path, 1).ok());
    {
        auto opened = WriteAheadLog::open(path);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        WriteAheadLog log = std::move(opened).value();
        for (Lsn lsn = 1; lsn <= 3; ++lsn) {
            const std::array<PageImage, 1> record{sealedImage(lsn + 10, lsn, 0x20)};
            auto appended = log.append(record);
            ASSERT_TRUE(appended.ok()) << appended.status().message();
        }
        ASSERT_TRUE(log.flushTo(3).ok());
    }
    ASSERT_EQ(fileBytes(path).size(), kHeader + 3 * kOneImageRecord);

    auto opened = WriteAheadLog::open(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    const WriteAheadLog& log = opened.value();
    ASSERT_EQ(log.recordCount(), 3u);

    // One byte inside the page of record 2's image, after open.
    const std::size_t flipAt = kHeader + kOneImageRecord + kRecordHeader + 8 + 1000;
    char byte = fileBytes(path)[flipAt];
    byte = static_cast<char>(byte ^ 0x40);
    overwriteAt(path, flipAt, &byte, 1);

    std::vector<Lsn> applied;
    const Status replayed = log.replay([&](Lsn lsn, std::span<const PageImage>) {
        applied.push_back(lsn);
        return Status::okStatus();
    });
    EXPECT_EQ(replayed.code(), StatusCode::Corruption) << replayed.message();
    EXPECT_EQ(replayed.message(), path + ": log record 2 changed after open");
    EXPECT_EQ(applied, std::vector<Lsn>{1});
}

// M-002-S8-pnvy
TEST(M7_WalChecks, M_002_S8_pnvy_validRecordCrcWithBadImageChecksumFailsOpen) {
    TempDir dir;
    const std::string path = (dir.path() / "store.gsdb.wal").string();
    ASSERT_TRUE(WriteAheadLog::writeFresh(path, 1).ok());

    // Record LSN 1 with one image of page 5 whose page checksum is wrong,
    // and a record CRC32 computed over the bytes as written.
    PageImage image = sealedImage(5, 1, 0x33);
    image.bytes[2000] ^= std::byte{0x01};
    std::vector<std::byte> record(kOneImageRecord, std::byte{0});
    const std::span<std::byte> bytes(record);
    putU32(bytes, 4, static_cast<std::uint32_t>(kOneImageRecord));
    putU64(bytes, 8, 1);
    putU32(bytes, 16, 1);
    putU64(bytes, kRecordHeader, 5);
    std::copy(image.bytes.begin(), image.bytes.end(), record.begin() + kRecordHeader + 8);
    putU32(bytes, 0, referenceCrc32(bytes.subspan(4)));
    appendBytes(path, record);

    auto opened = WriteAheadLog::open(path);
    ASSERT_FALSE(opened.ok()) << "open accepted an image with a wrong page checksum";
    EXPECT_EQ(opened.status().code(), StatusCode::Corruption) << opened.status().message();
    EXPECT_EQ(opened.status().message(),
              path + ": log record 1: the image of page 5 is inconsistent with its checksum or "
                     "page id");
}

}  // namespace
