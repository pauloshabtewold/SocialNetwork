#ifndef GRAPHSTORE_STORAGE_DURABLE_STORE_H
#define GRAPHSTORE_STORAGE_DURABLE_STORE_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "storage/buffer_pool.h"
#include "storage/disk_manager.h"
#include "storage/file_util.h"
#include "storage/page.h"
#include "storage/recovery.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"

namespace graphstore::storage {

// Steps of the write, checkpoint, replace and recovery protocols. Reaching
// the configured one returns IoError "<path>: simulated crash at <name>" and
// poisons the store, which leaves the files exactly as a kill -9 at that step
// would: completed writes stay in the OS cache and the pool writes nothing on
// destruction. Tests use them to reach every step deterministically.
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
    ReplaceAfterIndexRemove,
    IndexBuildAfterTempSync,
    IndexBuildAfterRename,
};

// post: the enumerator spelling of point, such as "OpAfterWalSync"
std::string_view crashPointName(CrashPoint point);

// Tallest B+ tree an index may hold.
inline constexpr std::uint16_t kMaxIndexHeight = 4;

// Which pages a lookup reads: the index trees or every record page.
enum class LookupPath {
    Index,
    Scan,
};

// Design defaults, not measured optima.
struct DurableOptions {
    // Buffer pool size: 64 pages, the size the snapshot path uses
    // (kDefaultStoreCacheBytes in src/db/network_store.h). At least
    // kWalMaxImages pages, because a mutation pins every page it touches.
    std::size_t cacheBytes = 64 * kPageSize;
    // A write first runs a checkpoint when the log holds this many records,
    // which bounds the log size and the recovery work. It runs before the
    // write, not after it, so a call returns Ok once its own record is durable
    // and a later step cannot turn that into an error.
    std::uint64_t checkpointRecords = 4096;
    CrashPoint crashPoint = CrashPoint::None;
    std::size_t indexCacheBytes = 64 * kPageSize;
    std::uint16_t indexMaxHeight = kMaxIndexHeight;
};

// A store file whose every change is durable when the call returns Ok: each
// mutation is one write-ahead log record of full page images, synced before
// the call returns and before any changed page can reach the data file. The
// data file stays a version-1 store; after a checkpoint or close it loads
// with loadUsers: page headers already carry an LSN, so the log needs no new
// store format. Open replays the log (redo only, by page LSN) and then
// resets it.
//
// One handle per store, in one process: open takes an exclusive flock on
// <path>.lock. Any I/O error inside a mutation, checkpoint or replaceAll
// poisons the handle: every later write returns IoError naming the first
// error until the store is reopened, because retrying a failed sync can
// silently drop data. The destructor writes nothing and only releases the
// lock, so dropping a handle leaves the files as a crash would and the next
// open recovers them.
//
// Not copyable or movable: the buffer pool points at the members.
class DurableStore {
    struct OpenKey {
        explicit OpenKey() = default;
    };

public:
    // post: the open store at path. A missing path is created empty with a
    //       fresh log; a store written by saveUsers gets a log starting after
    //       its largest page LSN; log records are replayed and the log reset.
    //       Errors: InvalidArgument for a cache below kWalMaxImages pages,
    //       IoError "<path>: the store is open in another handle or process",
    //       Corruption naming the file and page for a page that is still bad
    //       after replay, a page LSN at or above the log's next LSN, user ids
    //       that are not 0..n-1 in file order, or a friendship that names an
    //       unknown user or appears twice; and every loadUsers error
    static Result<std::unique_ptr<DurableStore>> open(const std::string& path,
                                                      DurableOptions options = {});

    DurableStore(OpenKey, std::string path, DurableOptions options);
    DurableStore(const DurableStore&) = delete;
    DurableStore& operator=(const DurableStore&) = delete;
    DurableStore(DurableStore&&) = delete;
    DurableStore& operator=(DurableStore&&) = delete;
    ~DurableStore() = default;

    // pre: row.id == userCount() and row.friends is empty
    // post: Ok once the user's record is durable; InvalidArgument or
    //       RecordTooLarge before anything is written
    Status addUser(const UserRow& row);

    // post: Ok once the missing directions of the friendship (a, b) and (b, a)
    //       are durable; InvalidArgument for an unknown id, a == b or a
    //       friendship whose two directions both exist
    Status addFriendship(std::uint64_t a, std::uint64_t b);

    // post: Ok once the removal of the present directions is durable;
    //       InvalidArgument for an unknown id or when neither direction exists.
    //       The last friendship record moves into the freed slot, so the
    //       friend order of one user may change.
    Status removeFriendship(std::uint64_t a, std::uint64_t b);

    // post: the store holds exactly rows, written as a fresh snapshot after a
    //       checkpoint and swapped in by rename; InvalidArgument when the ids
    //       are not 0..n-1, a friend id is unknown, a user lists itself or a
    //       friend twice, RecordTooLarge for a long name, both before anything
    //       is written
    Status replaceAll(const std::vector<UserRow>& rows);

    // post: every dirty page is in the synced data file and the log is reset
    //       by an atomic replace to start at the next LSN
    Status checkpoint();

    // post: checkpoints, then releases the files and the lock; later calls
    //       return InvalidArgument "<path>: the store is closed"
    Status close();

    // post: every row in file order, read through the buffer pool
    Result<std::vector<UserRow>> readAll();

    Result<std::optional<UserRow>> findUser(std::uint64_t id, LookupPath path = LookupPath::Index);
    Result<std::vector<std::uint64_t>> friendsOf(std::uint64_t id,
                                                 LookupPath path = LookupPath::Index);
    Result<bool> isFriend(std::uint64_t userId, std::uint64_t friendId,
                          LookupPath path = LookupPath::Index);
    Status verifyIndex();

    struct PoolStats {
        BufferPool::Stats data;
        BufferPool::Stats index;
    };
    PoolStats poolStats() const;
    std::uint64_t indexPageCount() const;

    std::uint64_t userCount() const;
    std::uint64_t friendRecordCount() const;
    std::uint64_t logRecordCount() const;
    // post: what the replay at open did; all zero when the log held nothing
    const RecoveryReport& lastRecovery() const;
    const std::string& path() const;

private:
    struct FriendKey {
        std::uint64_t userId = 0;
        std::uint64_t friendId = 0;

        bool operator==(const FriendKey&) const = default;
    };
    struct FriendKeyHash {
        std::size_t operator()(const FriendKey& key) const;
    };
    struct FriendPage {
        PageId id = 0;
        std::uint16_t slots = 0;
    };
    class PendingOp;

    Status openFiles();
    Status prepareFiles();
    Status recoverIfNeeded();
    Status openPoolAndIndex();
    Status buildIndex(const StoreContents& contents);

    Status refuseWrite() const;
    Status validateUserRow(const UserRow& row) const;
    Status validateRows(const std::vector<UserRow>& rows) const;
    Status checkUser(std::uint64_t id) const;
    bool hasFriendship(std::uint64_t userId, std::uint64_t friendId) const;
    Status checkpointIfDue();

    // post: build changes scratch copies only; the op is committed when build
    //       returns Ok, and any failure of either poisons the store
    Status runMutation(const std::function<Status(PendingOp&)>& build);
    Result<bool> recordFits(PendingOp& op, PageId id, std::size_t recordBytes);
    Status writeUser(PendingOp& op, const UserRow& row);
    Status insertIntoNewUserPage(PendingOp& op, std::span<const std::byte> record);
    // pre: first is the scratch copy of the first friend page
    // post: its records are on a new page at the end of the file and indexed
    //       there; an empty first friend page is just dropped from the list
    Status relocateFirstFriendPage(PendingOp& op, ConstPageSpan first);
    Status appendFriendRecord(PendingOp& op, std::uint64_t userId, std::uint64_t friendId);
    Status removeFriendRecord(PendingOp& op, std::uint64_t userId, std::uint64_t friendId);
    Status writeMetaCounts(PendingOp& op);
    std::optional<std::size_t> tailFriendPage() const;
    Status commit(PendingOp& op);

    Status runCheckpoint();
    Status resetLog();
    Status reopenData();
    Status crashAt(CrashPoint point) const;
    Status poison(Status cause);

    std::string path_;
    std::string walPath_;
    DurableOptions options_;
    RecoveryReport lastRecovery_;
    UniqueFd lock_;
    // Declared before pool_ so the pool, which points at both, goes first.
    std::optional<DiskManager> disk_;
    std::optional<WriteAheadLog> log_;
    std::optional<BufferPool> pool_;

    // In-memory index of the data file, enough to validate a mutation and to
    // find every page it touches without a scan.
    std::uint64_t userCount_ = 0;
    std::uint64_t friendRecordCount_ = 0;
    std::vector<PageId> userPages_;
    // FriendRecords pages in file order; pages after the tail (the last
    // non-empty one) are empty.
    std::vector<FriendPage> friendPages_;
    std::unordered_map<FriendKey, RecordLocation, FriendKeyHash> friendIndex_;

    bool closed_ = false;
    std::optional<std::string> firstError_;
};

}  // namespace graphstore::storage

#endif
