#ifndef GRAPHSTORE_STORAGE_DURABLE_STORE_H
#define GRAPHSTORE_STORAGE_DURABLE_STORE_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "storage/page.h"
#include "storage/recovery.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace graphstore::storage {

enum class CrashPoint {
    None,
    OpAfterWalWrite,
    OpAfterWalSync,
    CheckpointAfterFlush,
    CheckpointAfterDataSync,
    CheckpointAfterWalTempSync,
    CheckpointAfterWalRename,
    ReplaceAfterCheckpoint,
    ReplaceAfterSnapshotTempSync,
    ReplaceAfterSnapshotRename,
    RecoveryAfterReplay,
    RecoveryAfterDataSync,
};

std::string_view crashPointName(CrashPoint point);

struct DurableOptions {
    std::size_t cacheBytes = 64 * kPageSize;
    std::uint64_t checkpointRecords = 4096;
    CrashPoint crashPoint = CrashPoint::None;
};

class DurableStore {
public:
    static Result<std::unique_ptr<DurableStore>> open(const std::string& path,
                                                       DurableOptions options = {});

    DurableStore(const DurableStore&) = delete;
    DurableStore& operator=(const DurableStore&) = delete;
    DurableStore(DurableStore&&) = delete;
    DurableStore& operator=(DurableStore&&) = delete;
    ~DurableStore() = default;

    // pre: row.id == userCount(), row.friends empty
    Status addUser(const UserRow& row);
    Status addFriendship(std::uint64_t a, std::uint64_t b);
    Status removeFriendship(std::uint64_t a, std::uint64_t b);
    Status replaceAll(const std::vector<UserRow>& rows);
    Status checkpoint();
    Status close();
    Result<std::vector<UserRow>> readAll();

    std::uint64_t userCount() const;
    std::uint64_t friendRecordCount() const;
    std::uint64_t logRecordCount() const;
    const RecoveryReport& lastRecovery() const;
    const std::string& path() const;

private:
    DurableStore() = default;

    std::string path_;
    RecoveryReport lastRecovery_{};
};

}  // namespace graphstore::storage

#endif
