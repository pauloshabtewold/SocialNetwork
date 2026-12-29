#ifndef GRAPHSTORE_STORAGE_FILE_UTIL_H
#define GRAPHSTORE_STORAGE_FILE_UTIL_H

#include <cstddef>
#include <cstdint>
#include <string>

#include <sys/types.h>

#include "storage/status.h"

namespace graphstore::storage {

// File helpers shared by DiskManager, the snapshot writer and the write-ahead
// log, so every file the engine touches gets the same open hardening and the
// same durability promise.

// Owns one file descriptor and closes it on destruction. Move-only: a move
// hands the descriptor over and leaves the source owning none.
class UniqueFd {
public:
    UniqueFd() = default;
    // pre: fd is an open descriptor that nothing else closes, or -1
    explicit UniqueFd(int fd);
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept;
    UniqueFd& operator=(UniqueFd&& other) noexcept;
    ~UniqueFd();

    // post: the owned descriptor, or -1 when none is owned
    int get() const;

    // post: returns the owned descriptor and owns none; the caller closes it
    int release();

    // post: closes the owned descriptor, if any, and owns none
    void reset();

private:
    int fd_ = -1;
};

// post: the system message for the errno value err, the text std::strerror
//       gives; safe to call from several threads
std::string errnoText(int err);

// post: true when an entry is named path, false when lstat reports ENOENT; a
//       symlink counts and is not followed; IoError
//       "<path>: cannot read file status: <reason>" for any other lstat error
Result<bool> pathExists(const std::string& path);

// post: an open descriptor for path opened with flags (O_CREAT creates with
//       mode 0644), or IoError starting "<path>: " when the open fails, when
//       the last component of path is a symlink (symlinked parent directories
//       are followed) or when path is not a regular file; a FIFO is refused
//       without waiting for a writer
Result<UniqueFd> openRegularFile(const std::string& path, int flags);

// The single durability helper. F_FULLFSYNC on Apple platforms, falling back
// to fsync when it fails; fdatasync on Linux; fsync elsewhere.
// post: Ok once the data written through fd is on stable storage as far as
//       the OS can promise it, or IoError "<path>: sync failed: <reason>"
Status syncFile(int fd, const std::string& path);

// post: Ok once the directory holding path is synced, so a rename or create
//       of path inside it is durable; IoError naming the directory otherwise
Status syncParentDirectory(const std::string& path);

// post: Ok when path does not exist or is a regular file; IoError
//       "<path>: not a regular file" for a symlink, directory, FIFO or other
//       file type, without following a symlink
Status refuseNonRegularPath(const std::string& path);

// pre: tempPath and finalPath name entries of the same directory
// post: tempPath is renamed over finalPath and the directory is synced, so
//       finalPath names either the complete old file or the complete new one
//       at every moment; IoError naming finalPath on failure
Status replaceFileAtomically(const std::string& tempPath, const std::string& finalPath);

// post: Ok once nothing is named path; a symlink is removed itself, never its
//       target; IoError naming path when the entry cannot be removed (such as
//       a non-empty directory)
Status removeFileIfExists(const std::string& path);

// post: the number of bytes read at offset, which is less than count only when
//       the file ends first, or -1 with errno set
std::int64_t readFully(int fd, std::byte* buffer, std::size_t count, off_t offset);

// post: true once all count bytes are written at offset, or false with errno set
bool writeFully(int fd, const std::byte* buffer, std::size_t count, off_t offset);

}  // namespace graphstore::storage

#endif
