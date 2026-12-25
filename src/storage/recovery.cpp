#include "storage/recovery.h"

namespace graphstore::storage {

Result<RecoveryReport> recoverStore(DiskManager& disk, const WriteAheadLog&) {
    return Status(StatusCode::IoError, disk.path() + ": recoverStore is not implemented");
}

}  // namespace graphstore::storage
