#include "storage/recovery.h"

#include <algorithm>
#include <array>
#include <span>
#include <string>

// The per-image redo rule of recovery.h.

namespace graphstore::storage {

namespace {

using PageBuffer = std::array<std::byte, kPageSize>;

// post: the image is written to its page unless the page already holds LSN
//       lsn or a later one; report counts what happened
Status applyImage(DiskManager& disk, Lsn lsn, const PageImage& image, PageBuffer& scratch,
                  RecoveryReport& report) {
    const PageId pageCount = disk.pageCount();
    if (image.id > pageCount) {
        return Status(StatusCode::Corruption,
                      disk.path() + ": log record " + std::to_string(lsn) + " names page " +
                          std::to_string(image.id) + " past the end of the file (" +
                          std::to_string(pageCount) + " pages)");
    }
    bool repair = false;
    if (image.id == pageCount) {
        disk.allocatePage();
    } else {
        const Status read = disk.readPage(image.id, scratch);
        if (read.ok() && pageLsn(scratch) >= lsn) {
            ++report.imagesSkipped;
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
    ++report.imagesApplied;
    if (repair) {
        ++report.pagesRepaired;
    }
    return Status::okStatus();
}

}  // namespace

Result<RecoveryReport> recoverStore(DiskManager& disk, const WriteAheadLog& log) {
    RecoveryReport report;
    report.cutOffset = log.cutOffset();
    report.tornBytesCut = log.tornBytesCut();
    report.recordsCut = log.recordsCut();
    PageBuffer scratch{};
    const Status replayed = log.replay([&](Lsn lsn, std::span<const PageImage> images) {
        ++report.recordsScanned;
        for (const PageImage& image : images) {
            const Status applied = applyImage(disk, lsn, image, scratch, report);
            if (!applied.ok()) {
                return applied;
            }
        }
        return Status::okStatus();
    });
    if (!replayed.ok()) {
        return replayed;
    }
    const Status synced = disk.sync();
    if (!synced.ok()) {
        return synced;
    }
    return report;
}

Result<RecoveryReport> recoverStore(DiskManager&, DiskManager*, const WriteAheadLog&) {
    return Status(StatusCode::InvalidArgument, "recoverStore with an index file is not implemented");
}

}  // namespace graphstore::storage
