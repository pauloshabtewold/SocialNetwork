#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "storage/page.h"
#include "storage/slotted_page.h"
#include "storage/status.h"

namespace {

using graphstore::storage::initPage;
using graphstore::storage::kMaxRecordSize;
using graphstore::storage::kPageSize;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::SlottedPage;
using graphstore::storage::StatusCode;

using PageBuffer = std::array<std::byte, kPageSize>;
using Record = std::vector<std::byte>;

// A record of length bytes whose byte j is (seed + j) mod 256.
Record makeRecord(std::size_t length, std::size_t seed) {
    Record record(length);
    for (std::size_t j = 0; j < length; ++j) {
        record[j] = static_cast<std::byte>((seed + j) % 256);
    }
    return record;
}

// A page with a valid header for page 1 and an empty slot directory.
PageBuffer emptySlottedPage() {
    PageBuffer page{};
    initPage(PageSpan(page), 1, PageType::UserRecords);
    SlottedPage::format(PageSpan(page));
    return page;
}

void expectSlotHolds(const SlottedPage& slotted, std::uint16_t slot, const Record& expected) {
    auto read = slotted.read(slot);
    ASSERT_TRUE(read.ok()) << "slot " << slot << ": " << read.status().message();
    const std::span<const std::byte> bytes = read.value();
    ASSERT_EQ(bytes.size(), expected.size()) << "slot " << slot;
    EXPECT_TRUE(std::equal(bytes.begin(), bytes.end(), expected.begin())) << "slot " << slot;
}

TEST(SlottedPage, formatWritesEmptyDirectory) {
    PageBuffer page = emptySlottedPage();
    SlottedPage slotted{PageSpan(page)};

    EXPECT_EQ(slotted.slotCount(), 0u);
    EXPECT_EQ(slotted.freeSpace(), 4060u);
    // [32,34) slot count 0, [34,36) free-space end 4096, both little-endian.
    EXPECT_EQ(page[32], std::byte{0x00});
    EXPECT_EQ(page[33], std::byte{0x00});
    EXPECT_EQ(page[34], std::byte{0x00});
    EXPECT_EQ(page[35], std::byte{0x10});
}

TEST(SlottedPage, recordsOfDifferentLengthsReadBack) {
    PageBuffer page = emptySlottedPage();
    SlottedPage slotted{PageSpan(page)};

    const std::vector<std::size_t> lengths = {1, 17, 256, 1000, 3};
    std::vector<Record> records;
    std::size_t expectedFree = 4060;
    for (std::size_t i = 0; i < lengths.size(); ++i) {
        records.push_back(makeRecord(lengths[i], 31 * i + 7));
        auto inserted = slotted.insert(records.back());
        ASSERT_TRUE(inserted.ok()) << "record " << i << ": " << inserted.status().message();
        EXPECT_EQ(inserted.value(), i);
        expectedFree -= lengths[i] + 4;
        EXPECT_EQ(slotted.freeSpace(), expectedFree) << "after record " << i;
    }

    EXPECT_EQ(slotted.slotCount(), 5u);
    for (std::size_t i = 0; i < records.size(); ++i) {
        expectSlotHolds(slotted, static_cast<std::uint16_t>(i), records[i]);
    }
}

// M-003-S6-xfkd edge: slotted_page_test.cpp inserts 100-byte records until insert returns RecordTooLarge and every inserted slot still reads back its bytes and the count equals (4096 - 36) / 104 = 39
TEST(SlottedPage, M_003_S6_xfkd_hundredByteInsertsStopAt39AndAllReadBack) {
    PageBuffer page = emptySlottedPage();
    SlottedPage slotted{PageSpan(page)};

    std::vector<Record> accepted;
    bool refused = false;
    for (std::size_t i = 0; i < 100 && !refused; ++i) {
        Record record = makeRecord(100, i);
        auto inserted = slotted.insert(record);
        if (!inserted.ok()) {
            EXPECT_EQ(inserted.status().code(), StatusCode::RecordTooLarge)
                << inserted.status().message();
            refused = true;
            break;
        }
        EXPECT_EQ(inserted.value(), i);
        accepted.push_back(record);
    }

    ASSERT_TRUE(refused) << "no insert was refused";
    EXPECT_EQ(accepted.size(), 39u);
    EXPECT_EQ(slotted.slotCount(), 39u);
    EXPECT_EQ(slotted.freeSpace(), 4u);
    for (std::size_t i = 0; i < accepted.size(); ++i) {
        expectSlotHolds(slotted, static_cast<std::uint16_t>(i), accepted[i]);
    }
}

TEST(SlottedPage, recordOfMaxSizeFitsAndOneMoreIsRefused) {
    EXPECT_EQ(kMaxRecordSize, 4056u);

    PageBuffer page = emptySlottedPage();
    SlottedPage slotted{PageSpan(page)};
    const Record largest = makeRecord(4056, 3);
    auto inserted = slotted.insert(largest);
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    EXPECT_EQ(inserted.value(), 0u);
    EXPECT_EQ(slotted.freeSpace(), 0u);
    expectSlotHolds(slotted, 0, largest);

    PageBuffer other = emptySlottedPage();
    SlottedPage otherSlotted{PageSpan(other)};
    auto refused = otherSlotted.insert(makeRecord(4057, 3));
    ASSERT_FALSE(refused.ok());
    EXPECT_EQ(refused.status().code(), StatusCode::RecordTooLarge);
    EXPECT_EQ(otherSlotted.slotCount(), 0u);
}

TEST(SlottedPage, readOfSlotCountIsOutOfRange) {
    PageBuffer page = emptySlottedPage();
    SlottedPage slotted{PageSpan(page)};
    auto inserted = slotted.insert(makeRecord(10, 1));
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();

    auto read = slotted.read(1);
    ASSERT_FALSE(read.ok());
    EXPECT_EQ(read.status().code(), StatusCode::OutOfRange);

    PageBuffer empty = emptySlottedPage();
    SlottedPage emptySlotted{PageSpan(empty)};
    auto readEmpty = emptySlotted.read(0);
    ASSERT_FALSE(readEmpty.ok());
    EXPECT_EQ(readEmpty.status().code(), StatusCode::OutOfRange);
}

TEST(SlottedPage, slotOffsetPatchedOutOfRangeIsCorruption) {
    PageBuffer page = emptySlottedPage();
    {
        SlottedPage slotted{PageSpan(page)};
        auto inserted = slotted.insert(makeRecord(50, 9));
        ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    }

    // Slot 0 is (offset u16, length u16) at [36,40); offset 16 lies inside the header.
    page[36] = std::byte{0x10};
    page[37] = std::byte{0x00};
    SlottedPage patched{PageSpan(page)};
    auto read = patched.read(0);
    ASSERT_FALSE(read.ok());
    EXPECT_EQ(read.status().code(), StatusCode::Corruption);
}

TEST(SlottedPage, slotLengthPastPageEndIsCorruption) {
    PageBuffer page = emptySlottedPage();
    {
        SlottedPage slotted{PageSpan(page)};
        auto inserted = slotted.insert(makeRecord(50, 9));
        ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    }

    // The record sits at [4046,4096); length 51 would read one byte past the page.
    page[38] = std::byte{51};
    page[39] = std::byte{0x00};
    SlottedPage patched{PageSpan(page)};
    auto read = patched.read(0);
    ASSERT_FALSE(read.ok());
    EXPECT_EQ(read.status().code(), StatusCode::Corruption);
}

}  // namespace
