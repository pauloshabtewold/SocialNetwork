#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>

#include "storage/page.h"

namespace {

using graphstore::storage::checksumMatches;
using graphstore::storage::initPage;
using graphstore::storage::kPageHeaderSize;
using graphstore::storage::kPageSize;
using graphstore::storage::pageId;
using graphstore::storage::pageLsn;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::pageType;
using graphstore::storage::sealChecksum;
using graphstore::storage::setPageId;
using graphstore::storage::setPageLsn;

using PageBuffer = std::array<std::byte, kPageSize>;

TEST(Page, sizesMatchTheFormat) {
    EXPECT_EQ(kPageSize, 4096u);
    EXPECT_EQ(kPageHeaderSize, 32u);
}

TEST(Page, initPageZeroFillsAndWritesHeader) {
    PageBuffer page;
    page.fill(std::byte{0xFF});
    initPage(PageSpan(page), 42, PageType::UserRecords);

    EXPECT_EQ(pageId(page), 42u);
    EXPECT_EQ(pageType(page), PageType::UserRecords);
    EXPECT_EQ(pageLsn(page), 0u);

    // [4,6) type little-endian, [6,8) zero, [8,16) id, [16,24) LSN, [24,32) zero.
    EXPECT_EQ(page[4], std::byte{0x02});
    EXPECT_EQ(page[5], std::byte{0x00});
    EXPECT_EQ(page[6], std::byte{0x00});
    EXPECT_EQ(page[7], std::byte{0x00});
    EXPECT_EQ(page[8], std::byte{42});
    for (std::size_t i = 9; i < 16; ++i) {
        EXPECT_EQ(page[i], std::byte{0x00}) << "byte " << i;
    }
    for (std::size_t i = 16; i < kPageSize; ++i) {
        ASSERT_EQ(page[i], std::byte{0x00}) << "byte " << i;
    }
}

TEST(Page, headerFieldsAreLittleEndian) {
    PageBuffer page{};
    initPage(PageSpan(page), 0, PageType::FriendRecords);
    setPageId(PageSpan(page), 0x0102030405060708ull);
    setPageLsn(PageSpan(page), 0x1112131415161718ull);

    const std::array<std::byte, 8> expectedId = {
        std::byte{0x08}, std::byte{0x07}, std::byte{0x06}, std::byte{0x05},
        std::byte{0x04}, std::byte{0x03}, std::byte{0x02}, std::byte{0x01}};
    const std::array<std::byte, 8> expectedLsn = {
        std::byte{0x18}, std::byte{0x17}, std::byte{0x16}, std::byte{0x15},
        std::byte{0x14}, std::byte{0x13}, std::byte{0x12}, std::byte{0x11}};
    for (std::size_t i = 0; i < 8; ++i) {
        EXPECT_EQ(page[8 + i], expectedId[i]) << "id byte " << i;
        EXPECT_EQ(page[16 + i], expectedLsn[i]) << "lsn byte " << i;
    }
    EXPECT_EQ(page[4], std::byte{0x03});
    EXPECT_EQ(page[5], std::byte{0x00});
    EXPECT_EQ(pageId(page), 0x0102030405060708ull);
    EXPECT_EQ(pageLsn(page), 0x1112131415161718ull);
}

TEST(Page, sealedChecksumMatches) {
    PageBuffer page{};
    initPage(PageSpan(page), 7, PageType::UserRecords);
    page[100] = std::byte{0x5A};
    sealChecksum(PageSpan(page));
    EXPECT_TRUE(checksumMatches(page));
}

TEST(Page, anyFlippedBitBreaksTheChecksum) {
    PageBuffer page{};
    initPage(PageSpan(page), 3, PageType::FriendRecords);
    for (std::size_t i = kPageHeaderSize; i < kPageSize; ++i) {
        page[i] = static_cast<std::byte>(i * 31u);
    }
    sealChecksum(PageSpan(page));
    ASSERT_TRUE(checksumMatches(page));

    for (std::size_t i = 0; i < kPageSize; ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            const std::byte mask = static_cast<std::byte>(1u << bit);
            page[i] ^= mask;
            const bool matches = checksumMatches(page);
            page[i] ^= mask;
            ASSERT_FALSE(matches) << "byte " << i << " bit " << bit;
        }
    }
    EXPECT_TRUE(checksumMatches(page));
}

TEST(Page, allZeroPageFailsChecksum) {
    PageBuffer page{};
    EXPECT_FALSE(checksumMatches(page));
}

}  // namespace
