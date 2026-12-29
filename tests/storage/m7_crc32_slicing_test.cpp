#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string_view>
#include <vector>

#include "storage/crc32.h"

namespace {

using graphstore::storage::crc32;
using graphstore::storage::crc32Final;
using graphstore::storage::crc32Init;
using graphstore::storage::crc32Update;

constexpr std::size_t kMaxLength = 4200;
constexpr std::size_t kMaxOffset = 7;

// Bitwise IEEE CRC32 (reflected polynomial 0xEDB88320, init and final xor
// 0xFFFFFFFF), one bit per step, sharing nothing with the code under test.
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

std::vector<std::byte> seededBytes(std::uint64_t seed, std::size_t count) {
    std::mt19937_64 rng(seed);
    std::vector<std::byte> bytes(count);
    for (std::byte& b : bytes) {
        b = static_cast<std::byte>(rng() & 0xFF);
    }
    return bytes;
}

// M-002-S1-pnvy
TEST(M7_Crc32, M_002_S1_pnvy_checkValueOf123456789) {
    constexpr std::string_view text = "123456789";
    std::vector<std::byte> data;
    for (char c : text) {
        data.push_back(static_cast<std::byte>(c));
    }
    EXPECT_EQ(referenceCrc32(data), 0xCBF43926u);
    EXPECT_EQ(crc32(data), 0xCBF43926u);
    // At every start offset 0..7 inside a larger buffer.
    for (std::size_t offset = 0; offset <= kMaxOffset; ++offset) {
        std::vector<std::byte> buffer(offset + data.size() + 8, std::byte{0x5A});
        std::copy(data.begin(), data.end(), buffer.begin() + static_cast<std::ptrdiff_t>(offset));
        const std::span<const std::byte> at(buffer.data() + offset, data.size());
        EXPECT_EQ(crc32(at), 0xCBF43926u) << "offset " << offset;
    }
}

// M-002-S1-pnvy
TEST(M7_Crc32, M_002_S1_pnvy_everyLengthAndOffsetMatchesBitwiseReference) {
    const std::vector<std::byte> buffer = seededBytes(20261228, kMaxLength + kMaxOffset + 16);
    std::size_t mismatches = 0;
    for (std::size_t offset = 0; offset <= kMaxOffset; ++offset) {
        for (std::size_t length = 0; length <= kMaxLength; ++length) {
            const std::span<const std::byte> data(buffer.data() + offset, length);
            const std::uint32_t expected = referenceCrc32(data);
            const std::uint32_t got = crc32(data);
            if (got != expected && ++mismatches <= 10) {
                ADD_FAILURE() << "offset " << offset << " length " << length << ": crc32 "
                              << std::hex << got << " reference " << expected;
            }
        }
    }
    EXPECT_EQ(mismatches, 0u);
}

// M-002-S1-pnvy
TEST(M7_Crc32, M_002_S1_pnvy_updateOverSeededSplitPointsEqualsOneCall) {
    const std::vector<std::byte> buffer = seededBytes(77031, kMaxLength + kMaxOffset + 16);
    std::mt19937_64 rng(4242);
    for (int round = 0; round < 400; ++round) {
        const std::size_t offset = rng() % (kMaxOffset + 1);
        const std::size_t length = rng() % (kMaxLength + 1);
        const std::span<const std::byte> data(buffer.data() + offset, length);
        const std::uint32_t expected = referenceCrc32(data);

        std::uint32_t state = crc32Init();
        std::size_t at = 0;
        while (at < length) {
            // Even rounds cut short pieces, odd rounds anywhere in the rest.
            const std::size_t limit =
                round % 2 == 0 ? std::min<std::size_t>(length - at, 13) : length - at;
            const std::size_t piece = 1 + rng() % limit;
            state = crc32Update(state, data.subspan(at, piece));
            at += piece;
        }
        EXPECT_EQ(crc32Final(state), expected)
            << "round " << round << " offset " << offset << " length " << length;
        EXPECT_EQ(crc32(data), expected)
            << "round " << round << " offset " << offset << " length " << length;
    }
}

}  // namespace
