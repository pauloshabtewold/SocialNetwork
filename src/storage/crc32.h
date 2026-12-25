#ifndef GRAPHSTORE_STORAGE_CRC32_H
#define GRAPHSTORE_STORAGE_CRC32_H

#include <cstddef>
#include <cstdint>
#include <span>

namespace graphstore::storage {

std::uint32_t crc32(std::span<const std::byte> data);

std::uint32_t crc32Init();
std::uint32_t crc32Update(std::uint32_t state, std::span<const std::byte> data);
std::uint32_t crc32Final(std::uint32_t state);

}  // namespace graphstore::storage

#endif
