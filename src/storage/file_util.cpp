#include "storage/file_util.h"

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// POSIX open, sync, rename and unlink with the hardening and durability rules
// stated in file_util.h.

namespace graphstore::storage {

namespace {

constexpr mode_t kCreateMode = 0644;

std::string parentDirectory(const std::string& path) {
    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    return parent.empty() ? std::string(".") : parent.string();
}

}  // namespace

// std::strerror may return a static buffer shared between threads;
// std::generic_category builds the same text on strerror_r.
std::string errnoText(int err) {
    return std::generic_category().message(err);
}

Result<bool> pathExists(const std::string& path) {
    struct stat info {};
    if (::lstat(path.c_str(), &info) != 0) {
        const int err = errno;
        if (err == ENOENT) {
            return false;
        }
        return Status(StatusCode::IoError, path + ": cannot read file status: " + errnoText(err));
    }
    return true;
}

UniqueFd::UniqueFd(int fd) : fd_(fd) {}

UniqueFd::UniqueFd(UniqueFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

UniqueFd& UniqueFd::operator=(UniqueFd&& other) noexcept {
    if (this != &other) {
        reset();
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}

UniqueFd::~UniqueFd() {
    reset();
}

int UniqueFd::get() const {
    return fd_;
}

int UniqueFd::release() {
    return std::exchange(fd_, -1);
}

void UniqueFd::reset() {
    if (fd_ >= 0) {
        // A close error cannot be reported here; durability is promised by
        // syncFile, never by close.
        ::close(fd_);
        fd_ = -1;
    }
}

Result<UniqueFd> openRegularFile(const std::string& path, int flags) {
    // O_NOFOLLOW refuses a symlink as the last component of path, so a write
    // never lands in the file such a link points to. It does not cover
    // symlinked parent directories, and a hard link is not refused.
    // O_NONBLOCK keeps open from waiting for a writer when path is a FIFO;
    // the type check below then refuses it.
    UniqueFd fd(::open(path.c_str(), flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, kCreateMode));
    if (fd.get() < 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot open file: " + errnoText(err));
    }
    struct stat info {};
    if (::fstat(fd.get(), &info) != 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot read file size: " + errnoText(err));
    }
    if (!S_ISREG(info.st_mode)) {
        return Status(StatusCode::IoError, path + ": not a regular file");
    }
    const int statusFlags = ::fcntl(fd.get(), F_GETFL);
    if (statusFlags == -1 || ::fcntl(fd.get(), F_SETFL, statusFlags & ~O_NONBLOCK) == -1) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot clear O_NONBLOCK: " + errnoText(err));
    }
    return fd;
}

// Apple's fsync(2) says fsync moves data to the drive but the drive may keep
// it in its cache, and points to F_FULLFSYNC, which fcntl(2) documents as
// flushing the drive's buffered data to permanent storage. fcntl(2) also says
// F_FULLFSYNC is implemented only on HFS, MS-DOS (FAT), UDF and APFS, so any
// failure of it falls back to fsync. That fallback branch is untested: on APFS
// F_FULLFSYNC does not fail without fault injection.
Status syncFile(int fd, const std::string& path) {
#if defined(__APPLE__)
    int rc = ::fcntl(fd, F_FULLFSYNC);
    if (rc == -1) {
        rc = ::fsync(fd);
    }
#elif defined(__linux__)
    const int rc = ::fdatasync(fd);
#else
    const int rc = ::fsync(fd);
#endif
    if (rc != 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": sync failed: " + errnoText(err));
    }
    return Status::okStatus();
}

// Linux fsync(2) states that syncing a file does not make its directory entry
// durable; an explicit sync of the directory descriptor is needed for that.
Status syncParentDirectory(const std::string& path) {
    const std::string directory = parentDirectory(path);
    UniqueFd fd(::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (fd.get() < 0) {
        const int err = errno;
        return Status(StatusCode::IoError,
                      directory + ": cannot open directory: " + errnoText(err));
    }
    return syncFile(fd.get(), directory);
}

Status refuseNonRegularPath(const std::string& path) {
    struct stat info {};
    if (::lstat(path.c_str(), &info) != 0) {
        const int err = errno;
        if (err == ENOENT) {
            return Status::okStatus();
        }
        return Status(StatusCode::IoError, path + ": cannot read file status: " + errnoText(err));
    }
    if (!S_ISREG(info.st_mode)) {
        return Status(StatusCode::IoError, path + ": not a regular file");
    }
    return Status::okStatus();
}

// POSIX rename() keeps a link named finalPath visible throughout, referring
// to either the old or the new file, when both names are in one directory on
// one filesystem.
Status replaceFileAtomically(const std::string& tempPath, const std::string& finalPath) {
    if (std::rename(tempPath.c_str(), finalPath.c_str()) != 0) {
        const int err = errno;
        return Status(StatusCode::IoError,
                      finalPath + ": cannot rename " + tempPath + " over it: " + errnoText(err));
    }
    return syncParentDirectory(finalPath);
}

Status removeFileIfExists(const std::string& path) {
    if (::unlink(path.c_str()) != 0) {
        const int err = errno;
        if (err == ENOENT) {
            return Status::okStatus();
        }
        return Status(StatusCode::IoError, path + ": cannot remove file: " + errnoText(err));
    }
    return Status::okStatus();
}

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

}  // namespace graphstore::storage
