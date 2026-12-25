#ifndef GRAPHSTORE_STORAGE_DISK_MANAGER_H
#define GRAPHSTORE_STORAGE_DISK_MANAGER_H

#include <string>

#include "page.h"
#include "status.h"

namespace graphstore::storage {

class DiskManager {
public:
    static Result<DiskManager> create(const std::string& path);
    static Result<DiskManager> openReadWrite(const std::string& path);
    static Result<DiskManager> openReadOnly(const std::string& path);

    DiskManager(const DiskManager&) = delete;
    DiskManager& operator=(const DiskManager&) = delete;
    DiskManager(DiskManager&& other) noexcept;
    DiskManager& operator=(DiskManager&& other) noexcept;
    ~DiskManager();

    Status readPage(PageId id, PageSpan out);
    Status writePage(PageId id, PageSpan page);
    PageId allocatePage();
    PageId pageCount() const;
    Status sync();
    const std::string& path() const;

private:
    DiskManager() = default;

    int fd_ = -1;
    std::string path_;
    PageId pageCount_ = 0;
};

}  // namespace graphstore::storage

#endif
