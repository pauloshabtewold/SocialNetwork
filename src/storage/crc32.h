#ifndef GRAPHSTORE_STORAGE_CRC32_H
#define GRAPHSTORE_STORAGE_CRC32_H

#include <cstddef>
#include <cstdint>
#include <span>

namespace graphstore::storage {

// CRC32, IEEE 802.3 variant (reflected polynomial 0xEDB88320, initial value
// 0xFFFFFFFF, final XOR 0xFFFFFFFF). The ASCII bytes 123456789 give the
// published check value 0xCBF43926.

// post: returns the CRC32 of data; crc32 of empty input is 0
std::uint32_t crc32(std::span<const std::byte> data);

// Incremental form, so a record can be checksummed in pieces:
// crc32(data) == crc32Final(crc32Update(crc32Init(), data)).
std::uint32_t crc32Init();
std::uint32_t crc32Update(std::uint32_t state, std::span<const std::byte> data);
std::uint32_t crc32Final(std::uint32_t state);

}  // namespace graphstore::storage

#endif
