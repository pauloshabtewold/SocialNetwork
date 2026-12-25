#include "storage/wal.h"

namespace graphstore::storage {

std::string walPathFor(const std::string&) {
    return std::string();
}

Status WriteAheadLog::writeFresh(const std::string& path, Lsn) {
    return Status(StatusCode::IoError, path + ": writeFresh is not implemented");
}

Status WriteAheadLog::createAtomically(const std::string& path, Lsn) {
    return Status(StatusCode::IoError, path + ": createAtomically is not implemented");
}

Result<WriteAheadLog> WriteAheadLog::open(const std::string& path) {
    return Status(StatusCode::IoError, path + ": open is not implemented");
}

Status WriteAheadLog::replay(const std::function<Status(Lsn, std::span<const PageImage>)>&) const {
    return Status(StatusCode::IoError, path_ + ": replay is not implemented");
}

Result<Lsn> WriteAheadLog::append(std::span<const PageImage>) {
    return Status(StatusCode::IoError, path_ + ": append is not implemented");
}

Status WriteAheadLog::flushTo(Lsn) {
    return Status(StatusCode::IoError, path_ + ": flushTo is not implemented");
}

Lsn WriteAheadLog::startLsn() const { return 0; }
Lsn WriteAheadLog::nextLsn() const { return 0; }
Lsn WriteAheadLog::durableLsn() const { return 0; }
std::uint64_t WriteAheadLog::recordCount() const { return 0; }
std::uint64_t WriteAheadLog::cutOffset() const { return 0; }
std::uint64_t WriteAheadLog::tornBytesCut() const { return 0; }
std::uint64_t WriteAheadLog::recordsCut() const { return 0; }
const std::string& WriteAheadLog::path() const { return path_; }

}  // namespace graphstore::storage
