#ifndef GRAPHSTORE_STORAGE_DISK_MANAGER_H
#define GRAPHSTORE_STORAGE_DISK_MANAGER_H

#include <string>

#include "storage/page.h"
#include "storage/status.h"

namespace graphstore::storage {

// Owns one page file: a sequence of kPageSize pages, page N at byte offset
// N * kPageSize. I/O goes through pread and pwrite rather than mmap so the
// engine decides when and in which order every page reaches the file, which
// write-ahead logging (log record before data page) depends on. DiskManager
// never sets a page LSN: the durable store stamps it before a page is logged.
//
// Move-only: a move hands the file descriptor over and leaves the source closed.
class DiskManager {
public:
    // Every open refuses with IoError a symlink as the last component of path
    // (symlinked parent directories are followed) and anything that is not a
    // regular file, such as a FIFO or a directory. A hard link is not refused.
    // post: creates path, or truncates it to zero pages when it exists
    static Result<DiskManager> create(const std::string& path, PageId firstId = 0);
    // post: opens an existing file and never creates one; IoError when it cannot
    //       be opened, Corruption when its size is not a whole number of pages
    static Result<DiskManager> openReadWrite(const std::string& path, PageId firstId = 0);
    // post: as openReadWrite, with a descriptor that cannot write
    static Result<DiskManager> openReadOnly(const std::string& path, PageId firstId = 0);
    // post: creates path and never opens an existing file; IoError when path
    //       exists, including as a symlink
    static Result<DiskManager> createExclusive(const std::string& path, PageId firstId = 0);
    // post: as openReadWrite, but a size that is not a whole number of pages is
    //       accepted: pageCount() is rounded up, so the partial last page reads
    //       as OutOfRange "the file ends inside the page" and recovery can
    //       rewrite it
    static Result<DiskManager> openForRecovery(const std::string& path, PageId firstId = 0);

    DiskManager(const DiskManager&) = delete;
    DiskManager& operator=(const DiskManager&) = delete;
    DiskManager(DiskManager&& other) noexcept;
    DiskManager& operator=(DiskManager&&) = delete;
    ~DiskManager();

    // post: Ok with the page bytes in out once the CRC32 and the header page id
    //       both match; on any error out is zero-filled, so damaged bytes never
    //       reach the caller
    Status readPage(PageId id, PageSpan out);

    // pre: id < pageCount()
    // post: stamps the CRC32 into page's header, then writes it at its offset
    Status writePage(PageId id, PageSpan page);

    // post: returns pageCount() before the call and grows pageCount() by one;
    //       the file grows when that page is written
    PageId allocatePage();

    // post: pages in the file at open plus pages allocated since
    PageId pageCount() const;

    // post: the page id of the file's first page
    PageId firstId() const;

    // post: Ok once the written pages are on stable storage as far as the OS
    //       can promise it (syncFile in file_util.h)
    Status sync();

    const std::string& path() const;

private:
    DiskManager(int fd, std::string path, PageId pageCount);
    enum class SizeRule { WholePages, AllowPartialLastPage };
    static Result<DiskManager> openWithFlags(const std::string& path, int flags, SizeRule rule);
    void closeFile();

    int fd_ = -1;
    std::string path_;
    PageId pageCount_ = 0;
};

}  // namespace graphstore::storage

#endif
