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
using graphstore::storage::kPageSize;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::SlottedPage;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;

using PageBuffer = std::array<std::byte, kPageSize>;
using Record = std::vector<std::byte>;

// A 16-byte record whose byte j is (seed * 16 + j) mod 256.
Record friendRecord(std::size_t seed) {
    Record record(16);
    for (std::size_t j = 0; j < 16; ++j) {
        record[j] = static_cast<std::byte>((seed * 16 + j) % 256);
    }
    return record;
}

PageBuffer pageWithFriendRecords(std::size_t count, std::vector<Record>* records) {
    PageBuffer page{};
    initPage(PageSpan(page), 3, PageType::FriendRecords);
    SlottedPage::format(PageSpan(page));
    SlottedPage slotted{PageSpan(page)};
    for (std::size_t i = 0; i < count; ++i) {
        records->push_back(friendRecord(i + 1));
        auto slot = slotted.insert(records->back());
        EXPECT_TRUE(slot.ok()) << slot.status().message();
    }
    return page;
}

void expectSlotHolds(const SlottedPage& slotted, std::uint16_t slot, const Record& expected) {
    auto read = slotted.read(slot);
    ASSERT_TRUE(read.ok()) << "slot " << slot << ": " << read.status().message();
    const std::span<const std::byte> bytes = read.value();
    ASSERT_EQ(bytes.size(), expected.size()) << "slot " << slot;
    EXPECT_TRUE(std::equal(bytes.begin(), bytes.end(), expected.begin())) << "slot " << slot;
}

// M-002-S1-rzxd
TEST(SlotEdits, M_002_S1_rzxd_overwriteAndPopLastKeepOtherSlots) {
    std::vector<Record> records;
    PageBuffer page = pageWithFriendRecords(20, &records);
    SlottedPage slotted{PageSpan(page)};
    ASSERT_EQ(slotted.slotCount(), 20u);

    const Record replacement = friendRecord(200);
    const Status overwritten = slotted.overwrite(7, replacement);
    ASSERT_TRUE(overwritten.ok()) << overwritten.message();
    ASSERT_TRUE(slotted.validate().ok()) << slotted.validate().message();
    EXPECT_EQ(slotted.slotCount(), 20u);
    for (std::uint16_t slot = 0; slot < 20; ++slot) {
        expectSlotHolds(slotted, slot, slot == 7 ? replacement : records[slot]);
    }

    const std::size_t freeBefore = slotted.freeSpace();
    const Status popped = slotted.popLast();
    ASSERT_TRUE(popped.ok()) << popped.message();
    ASSERT_TRUE(slotted.validate().ok()) << slotted.validate().message();
    EXPECT_EQ(slotted.slotCount(), 19u);
    // The removed 16-byte record and its 4-byte slot are free again.
    EXPECT_EQ(slotted.freeSpace(), freeBefore + 20);
    for (std::uint16_t slot = 0; slot < 19; ++slot) {
        expectSlotHolds(slotted, slot, slot == 7 ? replacement : records[slot]);
    }
    EXPECT_EQ(slotted.read(19).status().code(), StatusCode::OutOfRange);
}

// M-002-S2-rzxd
TEST(SlotEdits, M_002_S2_rzxd_wrongLengthAndEmptyPopLeaveBytesUnchanged) {
    std::vector<Record> records;
    PageBuffer page = pageWithFriendRecords(20, &records);
    const PageBuffer before = page;
    SlottedPage slotted{PageSpan(page)};

    const Record shorter(15, std::byte{0xAA});
    const Record longer(17, std::byte{0xBB});
    EXPECT_EQ(slotted.overwrite(7, shorter).code(), StatusCode::InvalidArgument);
    EXPECT_TRUE(page == before);
    EXPECT_EQ(slotted.overwrite(7, longer).code(), StatusCode::InvalidArgument);
    EXPECT_TRUE(page == before);
    EXPECT_EQ(slotted.overwrite(20, friendRecord(300)).code(), StatusCode::OutOfRange);
    EXPECT_TRUE(page == before);

    PageBuffer empty{};
    initPage(PageSpan(empty), 4, PageType::FriendRecords);
    SlottedPage::format(PageSpan(empty));
    const PageBuffer emptyBefore = empty;
    SlottedPage emptySlotted{PageSpan(empty)};
    EXPECT_EQ(emptySlotted.popLast().code(), StatusCode::OutOfRange);
    EXPECT_TRUE(empty == emptyBefore);
    EXPECT_EQ(emptySlotted.slotCount(), 0u);
}

}  // namespace
