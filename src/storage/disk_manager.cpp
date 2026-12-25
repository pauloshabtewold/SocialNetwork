#include "disk_manager.h"

#include <utility>

namespace graphstore::storage {

Result<DiskManager> DiskManager::create(const std::string&) {
    return Status(StatusCode::IoError, {});
}

Result<DiskManager> DiskManager::openReadWrite(const std::string&) {
    return Status(StatusCode::IoError, {});
}

Result<DiskManager> DiskManager::openReadOnly(const std::string&) {
    return Status(StatusCode::IoError, {});
}

DiskManager::DiskManager(DiskManager&& other) noexcept
    : fd_(other.fd_), path_(std::move(other.path_)), pageCount_(other.pageCount_) {
    other.fd_ = -1;
}

DiskManager& DiskManager::operator=(DiskManager&&) noexcept { return *this; }

DiskManager::~DiskManager() = default;

Status DiskManager::readPage(PageId, PageSpan) { return Status(StatusCode::IoError, {}); }

Status DiskManager::writePage(PageId, PageSpan) { return Status(StatusCode::IoError, {}); }

PageId DiskManager::allocatePage() { return 0; }

PageId DiskManager::pageCount() const { return pageCount_; }

Status DiskManager::sync() { return Status(StatusCode::IoError, {}); }

const std::string& DiskManager::path() const { return path_; }

}  // namespace graphstore::storage
