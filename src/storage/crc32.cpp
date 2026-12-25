#include "crc32.h"

namespace graphstore::storage {

std::uint32_t crc32(std::span<const std::byte>) { return 0; }

std::uint32_t crc32Init() { return 0; }

std::uint32_t crc32Update(std::uint32_t, std::span<const std::byte>) { return 0; }

std::uint32_t crc32Final(std::uint32_t) { return 0; }

}  // namespace graphstore::storage
