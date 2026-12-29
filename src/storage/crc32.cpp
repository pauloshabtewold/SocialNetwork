#include "storage/crc32.h"

#include <array>
#include <cstddef>

// Slicing-by-8 CRC32; the variant and check value are stated in crc32.h.
// Eight bytes are folded per step through eight tables built at compile
// time, which gives the values of the byte-at-a-time form with fewer
// dependent steps. Hardware CRC instructions are not used: their intrinsic
// headers are outside the standard library the engine is limited to, and the
// common ARM instruction family computes CRC32C, not the IEEE polynomial the
// file formats store.

namespace graphstore::storage {

namespace {

constexpr std::uint32_t kPolynomial = 0xEDB88320u;

using Table = std::array<std::uint32_t, 256>;

// tables[0] is the byte-at-a-time table; tables[k][i] is the CRC32 state
// after byte i followed by k zero bytes, so tables[k] folds the byte that
// lies k positions before the end of an 8-byte step.
constexpr std::array<Table, 8> makeTables() {
    std::array<Table, 8> tables{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int bit = 0; bit < 8; ++bit) {
            c = (c & 1u) != 0 ? (kPolynomial ^ (c >> 1)) : (c >> 1);
        }
        tables[0][i] = c;
    }
    for (std::size_t k = 1; k < tables.size(); ++k) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            const std::uint32_t previous = tables[k - 1][i];
            tables[k][i] = tables[0][previous & 0xFFu] ^ (previous >> 8);
        }
    }
    return tables;
}

constexpr std::array<Table, 8> kTables = makeTables();

// Little-endian 32-bit word from four bytes, composed byte by byte so no
// load depends on alignment or aliasing.
std::uint32_t wordAt(const std::byte* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

}  // namespace

std::uint32_t crc32Init() {
    return 0xFFFFFFFFu;
}

std::uint32_t crc32Update(std::uint32_t state, std::span<const std::byte> data) {
    const std::byte* at = data.data();
    std::size_t left = data.size();
    for (; left >= 8; left -= 8, at += 8) {
        const std::uint32_t low = wordAt(at) ^ state;
        const std::uint32_t high = wordAt(at + 4);
        state = kTables[7][low & 0xFFu] ^ kTables[6][(low >> 8) & 0xFFu] ^
                kTables[5][(low >> 16) & 0xFFu] ^ kTables[4][low >> 24] ^
                kTables[3][high & 0xFFu] ^ kTables[2][(high >> 8) & 0xFFu] ^
                kTables[1][(high >> 16) & 0xFFu] ^ kTables[0][high >> 24];
    }
    for (; left > 0; --left, ++at) {
        state = kTables[0][(state ^ static_cast<std::uint32_t>(*at)) & 0xFFu] ^ (state >> 8);
    }
    return state;
}

std::uint32_t crc32Final(std::uint32_t state) {
    return state ^ 0xFFFFFFFFu;
}

std::uint32_t crc32(std::span<const std::byte> data) {
    return crc32Final(crc32Update(crc32Init(), data));
}

}  // namespace graphstore::storage
