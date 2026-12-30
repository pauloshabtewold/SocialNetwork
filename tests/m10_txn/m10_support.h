#ifndef GRAPHSTORE_TESTS_M10_TXN_M10_SUPPORT_H
#define GRAPHSTORE_TESTS_M10_TXN_M10_SUPPORT_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <system_error>
#include <vector>

// Helpers shared by the M10 transaction tests. Everything here works on raw
// file bytes or plain containers, never through the code under test.
namespace graphstore::test::m10 {

namespace fs = std::filesystem;

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m10_txn_test_" + std::to_string(rng()));
        fs::create_directories(path_);
    }
    ~ScratchDir() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

inline std::vector<unsigned char> fileBytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<unsigned char>(std::istreambuf_iterator<char>(in),
                                      std::istreambuf_iterator<char>());
}

inline void writeFileBytes(const fs::path& path, const std::vector<unsigned char>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

inline std::uint32_t readU32(const std::vector<unsigned char>& bytes, std::size_t at) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value |= static_cast<std::uint32_t>(bytes[at + i]) << (8 * i);
    }
    return value;
}

inline std::uint64_t readU64(const std::vector<unsigned char>& bytes, std::size_t at) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(bytes[at + i]) << (8 * i);
    }
    return value;
}

inline void writeU32(std::vector<unsigned char>& bytes, std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        bytes[at + i] = static_cast<unsigned char>(value >> (8 * i));
    }
}

inline void writeU64(std::vector<unsigned char>& bytes, std::size_t at, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        bytes[at + i] = static_cast<unsigned char>(value >> (8 * i));
    }
}

// One record header of a log file as the version 2 layout places it: CRC32
// at [0,4), length at [4,8), LSN at [8,16), image count at [16,20), flags
// at [20,24).
struct RawRecord {
    std::size_t offset = 0;
    std::uint32_t length = 0;
    std::uint64_t lsn = 0;
    std::uint32_t images = 0;
    std::uint32_t flags = 0;
};

// The record headers of the log bytes, walked by their length fields from
// the end of the 32-byte log header; stops at a header that does not fit.
inline std::vector<RawRecord> rawRecords(const std::vector<unsigned char>& log) {
    std::vector<RawRecord> records;
    std::size_t at = 32;
    while (at + 32 <= log.size()) {
        RawRecord record{at, readU32(log, at + 4), readU64(log, at + 8), readU32(log, at + 16),
                         readU32(log, at + 20)};
        if (record.length < 32 || at + record.length > log.size()) {
            break;
        }
        records.push_back(record);
        at += record.length;
    }
    return records;
}

}  // namespace graphstore::test::m10

#endif
