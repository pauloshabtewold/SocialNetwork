#ifndef GRAPHSTORE_STORAGE_RECOVERY_H
#define GRAPHSTORE_STORAGE_RECOVERY_H

#include <cstdint>

#include "storage/disk_manager.h"
#include "storage/status.h"
#include "storage/wal.h"

namespace graphstore::storage {

// What one redo pass did.
struct RecoveryReport {
    std::uint64_t recordsScanned = 0;
    // Images written into the data file, and images skipped because the page
    // already held that LSN or a later one.
    std::uint64_t imagesApplied = 0;
    std::uint64_t imagesSkipped = 0;
    // Images written over a page whose read failed: a torn page, a zero-filled
    // hole or a page cut short at the end of the file.
    std::uint64_t pagesRepaired = 0;
    // Where a torn log tail was cut when the log was opened (the end of the
    // last valid record), how many bytes were cut and how many records: 1 when
    // a tail was cut, else 0. Damage before later records is not cut; opening
    // the log refuses it with Corruption.
    std::uint64_t cutOffset = 0;
    std::uint64_t tornBytesCut = 0;
    std::uint64_t recordsCut = 0;
    // The data counters' meaning, for index images.
    std::uint64_t indexImagesApplied = 0;
    std::uint64_t indexImagesSkipped = 0;
    std::uint64_t indexPagesRepaired = 0;
    // 1 when DurableStore::open rebuilt the index file, else 0.
    std::uint64_t indexRebuilt = 0;
};

// Redo recovery: every image in the log, in LSN order, is written to its page
// unless the page reads Ok with a page LSN at or above the record's LSN, so a
// second pass over the same files writes nothing. An image for page id ==
// pageCount() extends the file; a larger id is Corruption naming the record
// and the page. No buffer pool is used, so nothing is cached across the pass.
// pre: disk was opened with openForRecovery
// post: the report, with the data file synced; the log is not reset
Result<RecoveryReport> recoverStore(DiskManager& disk, const WriteAheadLog& log);

// Redo over the data file and the index file: an image goes to index when
// isIndexPageId(image.id), else to data; with index == nullptr index images
// are skipped and counted nowhere.
Result<RecoveryReport> recoverStore(DiskManager& data, DiskManager* index,
                                    const WriteAheadLog& log);

}  // namespace graphstore::storage

#endif
