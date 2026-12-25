#include "storage/durable_store.h"

namespace graphstore::storage {

std::string_view crashPointName(CrashPoint) {
    return {};
}

Result<std::unique_ptr<DurableStore>> DurableStore::open(const std::string& path,
                                                         DurableOptions) {
    return Status(StatusCode::IoError, path + ": DurableStore::open is not implemented");
}

Status DurableStore::addUser(const UserRow&) {
    return Status(StatusCode::IoError, path_ + ": addUser is not implemented");
}

Status DurableStore::addFriendship(std::uint64_t, std::uint64_t) {
    return Status(StatusCode::IoError, path_ + ": addFriendship is not implemented");
}

Status DurableStore::removeFriendship(std::uint64_t, std::uint64_t) {
    return Status(StatusCode::IoError, path_ + ": removeFriendship is not implemented");
}

Status DurableStore::replaceAll(const std::vector<UserRow>&) {
    return Status(StatusCode::IoError, path_ + ": replaceAll is not implemented");
}

Status DurableStore::checkpoint() {
    return Status(StatusCode::IoError, path_ + ": checkpoint is not implemented");
}

Status DurableStore::close() {
    return Status(StatusCode::IoError, path_ + ": close is not implemented");
}

Result<std::vector<UserRow>> DurableStore::readAll() {
    return Status(StatusCode::IoError, path_ + ": readAll is not implemented");
}

std::uint64_t DurableStore::userCount() const { return 0; }
std::uint64_t DurableStore::friendRecordCount() const { return 0; }
std::uint64_t DurableStore::logRecordCount() const { return 0; }
const RecoveryReport& DurableStore::lastRecovery() const { return lastRecovery_; }
const std::string& DurableStore::path() const { return path_; }

}  // namespace graphstore::storage
