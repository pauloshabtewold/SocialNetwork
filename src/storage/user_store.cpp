#include "user_store.h"

namespace graphstore::storage {

Status saveUsers(const std::string&, const std::vector<UserRow>&, std::size_t) {
    return Status(StatusCode::IoError, {});
}

Result<std::vector<UserRow>> loadUsers(const std::string&, std::size_t) {
    return Status(StatusCode::IoError, {});
}

}  // namespace graphstore::storage
