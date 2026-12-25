#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "storage/crc32.h"

namespace {

using graphstore::storage::crc32;
using graphstore::storage::crc32Final;
using graphstore::storage::crc32Init;
using graphstore::storage::crc32Update;

std::vector<std::byte> bytesOf(std::string_view text) {
    std::vector<std::byte> bytes;
    for (char c : text) {
        bytes.push_back(static_cast<std::byte>(c));
    }
    return bytes;
}

// M-001-S1-xfkd
TEST(Crc32, M_001_S1_xfkd_checkValueOf123456789) {
    const std::vector<std::byte> data = bytesOf("123456789");
    EXPECT_EQ(crc32(data), 0xCBF43926u);
}

// M-001-S1-xfkd
TEST(Crc32, M_001_S1_xfkd_splitUpdateEqualsOneCall) {
    const std::vector<std::byte> data = bytesOf("123456789");
    const std::span<const std::byte> all(data);
    std::uint32_t state = crc32Init();
    state = crc32Update(state, all.first(4));
    state = crc32Update(state, all.subspan(4));
    EXPECT_EQ(crc32Final(state), 0xCBF43926u);
}

TEST(Crc32, emptyInputGivesZero) {
    EXPECT_EQ(crc32(std::span<const std::byte>()), 0u);
    EXPECT_EQ(crc32Final(crc32Update(crc32Init(), std::span<const std::byte>())), 0u);
}

}  // namespace
