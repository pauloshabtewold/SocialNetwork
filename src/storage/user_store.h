#ifndef GRAPHSTORE_STORAGE_USER_STORE_H
#define GRAPHSTORE_STORAGE_USER_STORE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "slotted_page.h"
#include "status.h"

namespace graphstore::storage {

struct UserRow {
    std::uint64_t id;
    std::string name;
    std::uint64_t birthYear;
    std::uint64_t zip;
    std::vector<std::uint64_t> friends;

    bool operator==(const UserRow&) const = default;
};

inline constexpr std::size_t kUserRecordFixedBytes = 28;
inline constexpr std::size_t kMaxNameBytes = kMaxRecordSize - kUserRecordFixedBytes;

Status saveUsers(const std::string& path, const std::vector<UserRow>& rows, std::size_t cacheBytes);
Result<std::vector<UserRow>> loadUsers(const std::string& path, std::size_t cacheBytes);

}  // namespace graphstore::storage

#endif
