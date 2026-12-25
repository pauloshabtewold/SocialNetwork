#include "storage/disk_manager.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

// POSIX file I/O for one page file. Reads verify and writes seal the page
// checksum here, so BufferPool never handles CRC32.

namespace graphstore::storage {

namespace {

constexpr mode_t kCreateMode = 0644;

std::string errnoText(int err) {
    return std::strerror(err);
}

std::string pagePrefix(const std::string& path, PageId id) {
    return path + ": page " + std::to_string(id) + ": ";
}

std::string pastEndMessage(const std::string& path, PageId id, PageId pageCount) {
    return path + ": page " + std::to_string(id) + " is past the end of the file (" +
           std::to_string(pageCount) + " pages)";
}

off_t pageOffset(PageId id) {
    return static_cast<off_t>(id * kPageSize);
}

// post: returns the number of bytes read, which is less than count only when
//       the file ends first, or -1 with errno set.
// The EINTR retry and the short-read continuation are not covered by a test:
// regular files on APFS and ext4 do not interrupt or shorten a read without
// fault injection.
std::int64_t readFully(int fd, std::byte* buffer, std::size_t count, off_t offset) {
    std::size_t done = 0;
    while (done < count) {
        const ssize_t n = ::pread(fd, buffer + done, count - done,
                                  offset + static_cast<off_t>(done));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            break;
        }
        done += static_cast<std::size_t>(n);
    }
    return static_cast<std::int64_t>(done);
}

// post: true once all count bytes are written, or false with errno set.
// The EINTR retry and the short-write continuation are untested for the same
// reason as in readFully.
bool writeFully(int fd, const std::byte* buffer, std::size_t count, off_t offset) {
    std::size_t done = 0;
    while (done < count) {
        const ssize_t n = ::pwrite(fd, buffer + done, count - done,
                                   offset + static_cast<off_t>(done));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            // A zero-byte pwrite of a non-empty buffer would repeat forever.
            errno = EIO;
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace

DiskManager::DiskManager(int fd, std::string path, PageId pageCount)
    : fd_(fd), path_(std::move(path)), pageCount_(pageCount) {}

DiskManager::DiskManager(DiskManager&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)),
      path_(std::move(other.path_)),
      pageCount_(std::exchange(other.pageCount_, 0)) {}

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

Result<DiskManager> DiskManager::create(const std::string& path) {
    return openWithFlags(path, O_CREAT | O_TRUNC | O_RDWR);
}

Result<DiskManager> DiskManager::openReadWrite(const std::string& path) {
    return openWithFlags(path, O_RDWR);
}

Result<DiskManager> DiskManager::openReadOnly(const std::string& path) {
    return openWithFlags(path, O_RDONLY);
}

Result<DiskManager> DiskManager::openWithFlags(const std::string& path, int flags) {
    // O_NOFOLLOW refuses a symlink as the last component of path, so a save
    // does not truncate the file such a link points to. It does not cover
    // symlinked parent directories, and a hard link is not refused.
    // O_NONBLOCK keeps open from waiting for a writer when path is a FIFO;
    // the type check below then refuses it.
    const int fd = ::open(path.c_str(), flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, kCreateMode);
    if (fd < 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot open file: " + errnoText(err));
    }
    // From here on the descriptor belongs to manager, which closes it on every
    // early return.
    DiskManager manager(fd, path, 0);
    struct stat info {};
    if (::fstat(fd, &info) != 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot read file size: " + errnoText(err));
    }
    if (!S_ISREG(info.st_mode)) {
        return Status(StatusCode::IoError, path + ": not a regular file");
    }
    const int statusFlags = ::fcntl(fd, F_GETFL);
    if (statusFlags == -1 || ::fcntl(fd, F_SETFL, statusFlags & ~O_NONBLOCK) == -1) {
        const int err = errno;
        return Status(StatusCode::IoError,
                      path + ": cannot clear O_NONBLOCK: " + errnoText(err));
    }
    const auto size = static_cast<std::uint64_t>(info.st_size);
    if (size % kPageSize != 0) {
        return Status(StatusCode::Corruption,
                      path + ": file size " + std::to_string(size) +
                          " is not a multiple of the " + std::to_string(kPageSize) +
                          "-byte page size");
    }
    manager.pageCount_ = size / kPageSize;
    return manager;
}

Status DiskManager::readPage(PageId id, PageSpan out) {
    const auto zeroOut = [out] { std::fill(out.begin(), out.end(), std::byte{0}); };
    // Every failure path leaves out zero-filled.
    const auto fail = [&zeroOut](StatusCode code, std::string message) {
        zeroOut();
        return Status(code, std::move(message));
    };
    if (id >= pageCount_) {
        return fail(StatusCode::OutOfRange, pastEndMessage(path_, id, pageCount_));
    }
    const std::int64_t got = readFully(fd_, out.data(), kPageSize, pageOffset(id));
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
    if (id >= pageCount_) {
        return Status(StatusCode::OutOfRange, pastEndMessage(path_, id, pageCount_));
    }
    sealChecksum(page);
    if (!writeFully(fd_, page.data(), kPageSize, pageOffset(id))) {
        return Status(StatusCode::IoError, pagePrefix(path_, id) + errnoText(errno));
    }
    return Status::okStatus();
}

PageId DiskManager::allocatePage() {
    return pageCount_++;
}

PageId DiskManager::pageCount() const {
    return pageCount_;
}

// Apple's fsync(2) says fsync moves data to the drive but the drive may keep
// it in its cache, and points to F_FULLFSYNC, which fcntl(2) documents as
// flushing the drive's buffered data to permanent storage. fcntl(2) also says
// F_FULLFSYNC is implemented only on HFS, MS-DOS (FAT), UDF and APFS, so any
// failure of it falls back to fsync. That fallback branch is untested: on APFS
// F_FULLFSYNC does not fail without fault injection.
Status DiskManager::sync() {
#if defined(__APPLE__)
    int rc = ::fcntl(fd_, F_FULLFSYNC);
    if (rc == -1) {
        rc = ::fsync(fd_);
    }
#elif defined(__linux__)
    const int rc = ::fdatasync(fd_);
#else
    const int rc = ::fsync(fd_);
#endif
    if (rc != 0) {
        return Status(StatusCode::IoError, path_ + ": sync failed: " + errnoText(errno));
    }
    return Status::okStatus();
}

Result<DiskManager> DiskManager::createExclusive(const std::string& path) {
    return Status(StatusCode::IoError, path + ": createExclusive is not implemented");
}

Result<DiskManager> DiskManager::openForRecovery(const std::string& path) {
    return Status(StatusCode::IoError, path + ": openForRecovery is not implemented");
}

const std::string& DiskManager::path() const {
    return path_;
}

}  // namespace graphstore::storage
