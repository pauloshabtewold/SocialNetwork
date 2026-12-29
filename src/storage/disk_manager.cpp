#include "storage/disk_manager.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "storage/file_util.h"

// POSIX file I/O for one page file. Reads verify and writes seal the page
// checksum here, so BufferPool never handles CRC32.

namespace graphstore::storage {

namespace {

std::string pagePrefix(const std::string& path, PageId id) {
    return path + ": page " + std::to_string(id) + ": ";
}

std::string pastEndMessage(const std::string& path, PageId id, PageId pageCount) {
    return path + ": page " + std::to_string(id) + " is past the end of the file (" +
           std::to_string(pageCount) + " pages)";
}

// pre: index is the page's position in the file (page id minus first id)
off_t pageOffset(PageId index) {
    return static_cast<off_t>(index * kPageSize);
}

}  // namespace

DiskManager::DiskManager(int fd, std::string path, PageId firstId, PageId pageCount)
    : fd_(fd), path_(std::move(path)), firstId_(firstId), pageCount_(pageCount) {}

DiskManager::DiskManager(DiskManager&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)),
      path_(std::move(other.path_)),
      firstId_(std::exchange(other.firstId_, 0)),
      pageCount_(other.pageCount_.exchange(0)) {}

DiskManager::~DiskManager() {
    closeFile();
}

void DiskManager::closeFile() {
    if (fd_ >= 0) {
        // A destructor cannot report a close error; durability is promised by
        // sync(), never by close.
        ::close(fd_);
        fd_ = -1;
    }
}

Result<DiskManager> DiskManager::create(const std::string& path, PageId firstId) {
    return openWithFlags(path, O_CREAT | O_TRUNC | O_RDWR, SizeRule::WholePages, firstId);
}

Result<DiskManager> DiskManager::openReadWrite(const std::string& path, PageId firstId) {
    return openWithFlags(path, O_RDWR, SizeRule::WholePages, firstId);
}

Result<DiskManager> DiskManager::openReadOnly(const std::string& path, PageId firstId) {
    return openWithFlags(path, O_RDONLY, SizeRule::WholePages, firstId);
}

Result<DiskManager> DiskManager::createExclusive(const std::string& path, PageId firstId) {
    return openWithFlags(path, O_CREAT | O_EXCL | O_RDWR, SizeRule::WholePages, firstId);
}

Result<DiskManager> DiskManager::openForRecovery(const std::string& path, PageId firstId) {
    return openWithFlags(path, O_RDWR, SizeRule::AllowPartialLastPage, firstId);
}

Result<DiskManager> DiskManager::openWithFlags(const std::string& path, int flags,
                                               SizeRule rule, PageId firstId) {
    Result<UniqueFd> opened = openRegularFile(path, flags);
    if (!opened.ok()) {
        return opened.status();
    }
    // From here on the descriptor belongs to manager, which closes it on every
    // early return.
    DiskManager manager(opened.value().release(), path, firstId, 0);
    struct stat info {};
    if (::fstat(manager.fd_, &info) != 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot read file size: " + errnoText(err));
    }
    const auto size = static_cast<std::uint64_t>(info.st_size);
    if (size % kPageSize != 0 && rule == SizeRule::WholePages) {
        return Status(StatusCode::Corruption,
                      path + ": file size " + std::to_string(size) +
                          " is not a multiple of the " + std::to_string(kPageSize) +
                          "-byte page size");
    }
    manager.pageCount_ = (size + kPageSize - 1) / kPageSize;
    return manager;
}

Status DiskManager::readPage(PageId id, PageSpan out) {
    // Every failure path leaves out zero-filled.
    const auto fail = [out](StatusCode code, std::string message) {
        std::fill(out.begin(), out.end(), std::byte{0});
        return Status(code, std::move(message));
    };
    const Status inRange = checkRange(id);
    if (!inRange.ok()) {
        return fail(inRange.code(), inRange.message());
    }
    const std::int64_t got = readFully(fd_, out.data(), kPageSize, pageOffset(id - firstId_));
    if (got < 0) {
        const int err = errno;
        return fail(StatusCode::IoError, pagePrefix(path_, id) + errnoText(err));
    }
    if (static_cast<std::size_t>(got) != kPageSize) {
        return fail(StatusCode::OutOfRange, pagePrefix(path_, id) + "the file ends inside the page");
    }
    if (!checksumMatches(out)) {
        return fail(StatusCode::Corruption, pagePrefix(path_, id) + "checksum mismatch");
    }
    const PageId stored = pageId(out);
    if (stored != id) {
        return fail(StatusCode::Corruption,
                    pagePrefix(path_, id) + "header holds page id " + std::to_string(stored));
    }
    return Status::okStatus();
}

Status DiskManager::writePage(PageId id, PageSpan page) {
    const Status inRange = checkRange(id);
    if (!inRange.ok()) {
        return inRange;
    }
    sealChecksum(page);
    if (!writeFully(fd_, page.data(), kPageSize, pageOffset(id - firstId_))) {
        const int err = errno;
        return Status(StatusCode::IoError, pagePrefix(path_, id) + errnoText(err));
    }
    return Status::okStatus();
}

PageId DiskManager::allocatePage() {
    return firstId_ + pageCount_.fetch_add(1);
}

PageId DiskManager::firstId() const {
    return firstId_;
}

Status DiskManager::checkRange(PageId id) const {
    if (id < firstId_) {
        return Status(StatusCode::OutOfRange, path_ + ": page " + std::to_string(id) +
                                                  " is below the first page id " +
                                                  std::to_string(firstId_) + " of the file");
    }
    // Loaded once, so the check and its message use the same count.
    const PageId pageCount = pageCount_.load();
    if (id - firstId_ >= pageCount) {
        return Status(StatusCode::OutOfRange, pastEndMessage(path_, id, pageCount));
    }
    return Status::okStatus();
}

PageId DiskManager::pageCount() const {
    return pageCount_.load();
}

Status DiskManager::sync() {
    return syncFile(fd_, path_);
}

const std::string& DiskManager::path() const {
    return path_;
}

}  // namespace graphstore::storage
