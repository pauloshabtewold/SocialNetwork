#include "storage/recovery.h"

#include <algorithm>
#include <array>
#include <span>
#include <string>

#include "storage/btree.h"

// The per-image redo rule of recovery.h.

namespace graphstore::storage {

namespace {

using PageBuffer = std::array<std::byte, kPageSize>;

// The counters of one file in RecoveryReport.
struct ImageCounters {
    std::uint64_t& applied;
    std::uint64_t& skipped;
    std::uint64_t& repaired;
};

// post: the image is written to its page unless the page already holds LSN
//       lsn or a later one; counters count what happened
Status applyImage(DiskManager& disk, Lsn lsn, const PageImage& image, PageBuffer& scratch,
                  ImageCounters counters) {
    const PageId pageCount = disk.pageCount();
    const PageId end = disk.firstId() + pageCount;
    if (image.id > end) {
        return Status(StatusCode::Corruption,
                      disk.path() + ": log record " + std::to_string(lsn) + " names " +
                          nodeName(image.id) + " past the end of the file (" +
                          std::to_string(pageCount) + " pages)");
    }
    bool repair = false;
    if (image.id == end) {
        disk.allocatePage();
    } else {
        const Status read = disk.readPage(image.id, scratch);
        if (read.ok() && pageLsn(scratch) >= lsn) {
            ++counters.skipped;
            return Status::okStatus();
        }
        if (read.code() == StatusCode::IoError) {
            return read;
        }
        repair = !read.ok();
    }
    std::ranges::copy(image.bytes, scratch.begin());
    const Status written = disk.writePage(image.id, scratch);
    if (!written.ok()) {
        return written;
    }
    ++counters.applied;
    if (repair) {
        ++counters.repaired;
    }
    return Status::okStatus();
}

Status syncBoth(DiskManager& data, DiskManager* index) {
    const Status synced = data.sync();
    if (!synced.ok() || index == nullptr) {
        return synced;
    }
    return index->sync();
}

}  // namespace

Result<RecoveryReport> recoverStore(DiskManager& data, DiskManager* index,
                                    const WriteAheadLog& log) {
    RecoveryReport report;
    report.cutOffset = log.cutOffset();
    report.tornBytesCut = log.tornBytesCut();
    report.recordsCut = log.recordsCut();
    report.groupRecordsCut = log.groupRecordsCut();
    const ImageCounters dataCounters{report.imagesApplied, report.imagesSkipped,
                                     report.pagesRepaired};
    const ImageCounters indexCounters{report.indexImagesApplied, report.indexImagesSkipped,
                                      report.indexPagesRepaired};
    PageBuffer scratch{};
    const Status replayed = log.replay([&](Lsn lsn, std::span<const PageImage> images) {
        ++report.recordsScanned;
        for (const PageImage& image : images) {
            // Routed before any counter or file is touched, so a data-only
            // pass reports exactly what it would for a log without index
            // images.
            const bool indexImage = isIndexPageId(image.id);
            if (indexImage && index == nullptr) {
                continue;
            }
            const Status applied =
                indexImage ? applyImage(*index, lsn, image, scratch, indexCounters)
                           : applyImage(data, lsn, image, scratch, dataCounters);
            if (!applied.ok()) {
                return applied;
            }
        }
        return Status::okStatus();
    });
    if (!replayed.ok()) {
        return replayed;
    }
    const Status synced = syncBoth(data, index);
    if (!synced.ok()) {
        return synced;
    }
    return report;
}

Result<RecoveryReport> recoverStore(DiskManager& disk, const WriteAheadLog& log) {
    return recoverStore(disk, nullptr, log);
}

}  // namespace graphstore::storage
