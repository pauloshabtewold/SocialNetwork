#ifndef GRAPHSTORE_TESTS_STORAGE_DURABLE_TEST_SUPPORT_H
#define GRAPHSTORE_TESTS_STORAGE_DURABLE_TEST_SUPPORT_H

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"

// Helpers shared by the M-002 durable store tests. Everything here works on
// raw file bytes or plain containers, never through the code under test.
namespace graphstore::test::durable {

using storage::DurableOptions;
using storage::DurableStore;
using storage::kPageSize;
using storage::PageId;
using storage::PageSpan;
using storage::PageType;
using storage::UserRow;

using Bytes = std::vector<std::byte>;

inline Bytes readBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<char> chars((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Bytes bytes(chars.size());
    std::transform(chars.begin(), chars.end(), bytes.begin(),
                   [](char c) { return static_cast<std::byte>(c); });
    return bytes;
}

inline void writeBytes(const std::filesystem::path& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

inline void copyFile(const std::filesystem::path& from, const std::filesystem::path& to) {
    std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing);
}

// Sets the page LSN field of page id in the file and reseals its CRC32, the
// way a writer that stamped that LSN would have left it.
inline void patchPageLsn(const std::filesystem::path& path, PageId id, std::uint64_t lsn) {
    Bytes bytes = readBytes(path);
    ASSERT_GE(bytes.size(), (id + 1) * kPageSize);
    PageSpan page(bytes.data() + id * kPageSize, kPageSize);
    storage::setPageLsn(page, lsn);
    storage::sealChecksum(page);
    writeBytes(path, bytes);
}

// Page types of every whole page in the file, read from the raw bytes.
inline std::vector<PageType> pageTypesInFileOrder(const std::filesystem::path& path) {
    Bytes bytes = readBytes(path);
    std::vector<PageType> types;
    for (std::size_t offset = 0; offset + kPageSize <= bytes.size(); offset += kPageSize) {
        types.push_back(storage::pageType(
            storage::ConstPageSpan(bytes.data() + offset, kPageSize)));
    }
    return types;
}

// Rows with each friend list sorted, so a comparison checks friendship sets.
inline std::vector<UserRow> normalized(std::vector<UserRow> rows) {
    for (UserRow& row : rows) {
        std::sort(row.friends.begin(), row.friends.end());
    }
    return rows;
}

// The in-memory model: users in id order and a set of directed friendships.
class Model {
public:
    void addUser(const UserRow& row) { users_.push_back({row.id, row.name, row.birthYear, row.zip, {}}); }

    // Both directions, as DurableStore::addFriendship writes them.
    void addFriendship(std::uint64_t a, std::uint64_t b) {
        edges_.insert({a, b});
        edges_.insert({b, a});
    }

    void removeFriendship(std::uint64_t a, std::uint64_t b) {
        edges_.erase({a, b});
        edges_.erase({b, a});
    }

    bool hasFriendship(std::uint64_t a, std::uint64_t b) const {
        return edges_.count({a, b}) != 0 || edges_.count({b, a}) != 0;
    }

    void replaceAll(const std::vector<UserRow>& rows) {
        users_.clear();
        edges_.clear();
        for (const UserRow& row : rows) {
            addUser(row);
            for (std::uint64_t friendId : row.friends) {
                edges_.insert({row.id, friendId});
            }
        }
    }

    std::uint64_t userCount() const { return users_.size(); }

    // Each friendship once, as (smaller id, larger id).
    std::vector<std::pair<std::uint64_t, std::uint64_t>> friendships() const {
        std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs;
        for (const auto& [a, b] : edges_) {
            if (a < b) {
                pairs.emplace_back(a, b);
            }
        }
        return pairs;
    }

    std::vector<UserRow> rows() const {
        std::vector<UserRow> rows = users_;
        for (const auto& [a, b] : edges_) {
            rows[a].friends.push_back(b);
        }
        return normalized(std::move(rows));
    }

private:
    std::vector<UserRow> users_;
    std::set<std::pair<std::uint64_t, std::uint64_t>> edges_;
};

struct NamedCrashPoint {
    storage::CrashPoint point;
    const char* name;
};

// The eleven crash points with the names crashPointName must give them.
inline constexpr std::array<NamedCrashPoint, 11> kCrashPoints{{
    {storage::CrashPoint::OpAfterWalWrite, "OpAfterWalWrite"},
    {storage::CrashPoint::OpAfterWalSync, "OpAfterWalSync"},
    {storage::CrashPoint::CheckpointAfterFlush, "CheckpointAfterFlush"},
    {storage::CrashPoint::CheckpointAfterDataSync, "CheckpointAfterDataSync"},
    {storage::CrashPoint::CheckpointAfterWalTempSync, "CheckpointAfterWalTempSync"},
    {storage::CrashPoint::CheckpointAfterWalRename, "CheckpointAfterWalRename"},
    {storage::CrashPoint::ReplaceAfterCheckpoint, "ReplaceAfterCheckpoint"},
    {storage::CrashPoint::ReplaceAfterSnapshotTempSync, "ReplaceAfterSnapshotTempSync"},
    {storage::CrashPoint::ReplaceAfterSnapshotRename, "ReplaceAfterSnapshotRename"},
    {storage::CrashPoint::RecoveryAfterReplay, "RecoveryAfterReplay"},
    {storage::CrashPoint::RecoveryAfterDataSync, "RecoveryAfterDataSync"},
}};

inline bool namesCrash(const storage::Status& status, const char* pointName) {
    return status.code() == storage::StatusCode::IoError &&
           status.message().find(std::string("simulated crash at ") + pointName) !=
               std::string::npos;
}

inline std::unique_ptr<DurableStore> mustOpen(const std::string& path,
                                              DurableOptions options = {}) {
    auto opened = DurableStore::open(path, options);
    if (!opened.ok()) {
        ADD_FAILURE() << "DurableStore::open(" << path << "): " << opened.status().message();
        return nullptr;
    }
    return std::move(opened).value();
}

// Rows the store returns, with friend lists sorted.
inline std::vector<UserRow> readNormalized(DurableStore& store) {
    auto rows = store.readAll();
    if (!rows.ok()) {
        ADD_FAILURE() << "readAll: " << rows.status().message();
        return {};
    }
    return normalized(std::move(rows).value());
}

}  // namespace graphstore::test::durable

#endif
