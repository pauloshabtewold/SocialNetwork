#ifndef GRAPHSTORE_STORAGE_WAL_H
#define GRAPHSTORE_STORAGE_WAL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "storage/page.h"
#include "storage/status.h"

namespace graphstore::storage {

using Lsn = std::uint64_t;

inline constexpr std::size_t kWalHeaderSize = 32;
inline constexpr std::size_t kWalRecordHeaderSize = 32;
inline constexpr std::size_t kWalImageBytes = 8 + kPageSize;
inline constexpr std::size_t kWalMaxImages = 8;
inline constexpr std::string_view kWalMagic = "GRAPHWAL";
inline constexpr std::uint32_t kWalFormatVersion = 1;

std::string walPathFor(const std::string& storePath);

struct PageImage {
    PageId id;
    std::array<std::byte, kPageSize> bytes;
};

class WriteAheadLog {
public:
    static Status writeFresh(const std::string& path, Lsn startLsn);
    static Status createAtomically(const std::string& path, Lsn startLsn);
    static Result<WriteAheadLog> open(const std::string& path);

    WriteAheadLog(const WriteAheadLog&) = delete;
    WriteAheadLog& operator=(const WriteAheadLog&) = delete;
    WriteAheadLog(WriteAheadLog&&) noexcept = default;
    WriteAheadLog& operator=(WriteAheadLog&&) = delete;
    ~WriteAheadLog() = default;

    Status replay(const std::function<Status(Lsn, std::span<const PageImage>)>& apply) const;
    Result<Lsn> append(std::span<const PageImage> images);
    Status flushTo(Lsn lsn);

    Lsn startLsn() const;
    Lsn nextLsn() const;
    Lsn durableLsn() const;
    std::uint64_t recordCount() const;
    std::uint64_t cutOffset() const;
    std::uint64_t tornBytesCut() const;
    std::uint64_t recordsCut() const;
    const std::string& path() const;

private:
    WriteAheadLog() = default;

    std::string path_;
};

}  // namespace graphstore::storage

#endif
