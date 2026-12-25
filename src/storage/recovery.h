#ifndef GRAPHSTORE_STORAGE_RECOVERY_H
#define GRAPHSTORE_STORAGE_RECOVERY_H

#include <cstdint>

#include "storage/disk_manager.h"
#include "storage/status.h"
#include "storage/wal.h"

namespace graphstore::storage {

struct RecoveryReport {
    std::uint64_t recordsScanned;
    std::uint64_t imagesApplied;
    std::uint64_t imagesSkipped;
    std::uint64_t pagesRepaired;
    std::uint64_t cutOffset;
    std::uint64_t tornBytesCut;
    std::uint64_t recordsCut;
};

// pre: disk opened with openForRecovery
Result<RecoveryReport> recoverStore(DiskManager& disk, const WriteAheadLog& log);

}  // namespace graphstore::storage

#endif
