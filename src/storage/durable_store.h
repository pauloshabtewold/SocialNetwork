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

#include "storage/btree.h"
#include "storage/buffer_pool.h"
#include "storage/disk_manager.h"
#include "storage/file_util.h"
#include "storage/index_file.h"
#include "storage/page.h"
#include "storage/recovery.h"
#include "storage/shared_latch.h"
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
    // applyBatch: the first record of a group synced, the closing record
    // written but not synced, and the closing record synced before any pool
    // frame took the group's images.
    TxnAfterFirstRecordSync,
    TxnAfterLastRecordWrite,
    TxnAfterCommitSync,
    // applyShipped: the shipped records synced to the follower's log, and
    // replayed into its data file before the log reset. installSnapshot: the
    // old log unlinked, and the snapshot renamed over the data file before
    // the fresh log exists.
    ReplAfterLogSync,
    ReplAfterReplay,
    SnapshotAfterWalUnlink,
    SnapshotAfterRename,
    // applyShipped: the first record of a batch of two or more synced and the
    // second not yet written.
    ReplAfterFirstRecordSync,
};

// post: the enumerator spelling of point, such as "OpAfterWalSync"
std::string_view crashPointName(CrashPoint point);

// How a lookup finds its answer: Index descends the B+ trees of <path>.idx
// through the index buffer pool; Scan reads the record pages in file order
// through the data buffer pool. Both return identical results, so one program
// can time the same question with and without the index.
enum class LookupPath {
    Index,
    Scan,
};

// One change of a transaction for DurableStore::applyBatch: AddUser stores
// row (its id the next id, no friends), AddFriendship and RemoveFriendship
// the pair a, b.
struct BatchOp {
    enum Kind { AddUser, AddFriendship, RemoveFriendship };
    Kind kind = Kind::AddUser;
    UserRow row;
    std::uint64_t a = 0;
    std::uint64_t b = 0;
};

// The existence rule of addFriendship, removeFriendship and applyBatch for
// the pair a, b, given whether a lists b (abStored) and b lists a (baStored).
// post: "friendship a-b already exists" for an add when both directions are
//       stored, "friendship a-b does not exist" for a remove when neither is,
//       and an empty string when the change passes this rule
std::string friendshipRefusal(BatchOp::Kind kind, std::uint64_t a, std::uint64_t b,
                              bool abStored, bool baStored);

// What the last committed applyBatch wrote: its log records and the data and
// index pages they hold.
struct BatchStats {
    std::uint64_t records = 0;
    std::size_t dataPages = 0;
    std::size_t indexPages = 0;
};

// Pool frames a transaction leaves unpinned: its build pins every page it
// touches while each read pins one more frame at a time, so two spare frames
// keep a read inside the build from finding the pool full. A design default.
inline constexpr std::size_t kTxnFrameReserve = 2;

// Design defaults, not measured optima.
struct DurableOptions {
    // Data buffer pool size: 64 pages, the size the snapshot path uses
    // (kDefaultStoreCacheBytes in src/db/network_store.h). At least
    // kMaxDataImages pages, because a mutation pins every data page it touches.
    std::size_t cacheBytes = 64 * kPageSize;
    // Index buffer pool size: 64 pages. At least kMaxIndexImages pages,
    // because a mutation pins every index page it touches in this pool.
    std::size_t indexCacheBytes = 64 * kPageSize;
    // Levels either tree may grow to, 1 to kMaxIndexHeight. The cap bounds
    // the index images of one mutation; lower values exist so tests can reach
    // the full-index refusal with few keys.
    std::uint16_t indexMaxHeight = kMaxIndexHeight;
    // A write first runs a checkpoint when the log holds this many records,
    // which bounds the log size and the recovery work. It runs before the
    // write, not after it, so a call returns Ok once its own record is durable
    // and a later step cannot turn that into an error.
    std::uint64_t checkpointRecords = 4096;
    CrashPoint crashPoint = CrashPoint::None;
    // true lets open create a store on a path with no data file, which only
    // a load wants; the graphstore CLI (except load) and graphstore_server
    // pass false so a store removed between their own check and the open is
    // reported missing, never recreated empty.
    bool createIfMissing = true;
    // Test seam: when set, open calls it after it opens <path>.lock and before
    // it takes the flock, once per attempt, so a test can change the files in
    // that window.
    std::function<void()> afterLockFileOpen;
    // Test seam: when set, open calls it when its O_CREAT | O_EXCL open of
    // <path>.lock found the file, before it reopens the file without
    // O_CREAT, so a test can unlink the lock file in that window.
    std::function<void()> betweenLockFileOpens;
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
// <path>.idx is part of the store: an index file whose B+ trees map user ids
// to record locations and hold every friendship key. Its pages are logged in
// the same record as the data pages of each mutation, so a mutation stays one
// atomic record. It is derived data: open rebuilds it from the records when it
// is missing or bound to other records, and a snapshot removes it before the
// snapshot is renamed over the data file. Damage to it is reported, never
// rebuilt over.
// Lookups read the trees or the record pages and never the in-memory
// friendship -> location map, which only the write path uses.
//
// Threads: findUser, friendsOf, isFriend, readAll, verifyIndex, userCount,
// friendRecordCount, logRecordCount, poolStats, indexPageCount and lastBatch
// hold the store latch shared and run in parallel with each other. addUser,
// addFriendship, removeFriendship, applyBatch, replaceAll, checkpoint and
// close hold it
// alone, so a reader sees the store before or after a whole mutation, never
// half of one, and a mutation never meets a reader's pin. A waiting writer
// blocks new readers. path() and lastRecovery() are fixed once open returns
// and take no latch. The destructor must not run while another thread uses
// the store. The flock taken by open still allows one handle per store.
// A read pins one frame at a time and verifyIndex pins two, so N reader
// threads need at most 2N frames per pool; a reader that finds every frame
// pinned gets PoolFull and the store stays usable.
//
// Not copyable or movable: the buffer pool points at the members.
class DurableStore {
    struct OpenKey {
        explicit OpenKey() = default;
    };

public:
    // post: the open store at path. With options.createIfMissing a missing
    //       path is created empty with a fresh log; without it a path with no
    //       data file is NotFound "<path>: no store at this path" and no file
    //       this call created is left there (a <path>.lock that existed
    //       before the call stays). A missing data file with a log that holds
    //       records is Corruption either way. A store written by saveUsers
    //       gets a log starting after its largest page LSN, and a <path>.idx
    //       found beside a data file with no log is removed and rebuilt from
    //       the records; log records are replayed and the log reset.
    //       Errors: InvalidArgument for a cache below kMaxDataImages pages,
    //       InvalidArgument for indexCacheBytes below kMaxIndexImages pages,
    //       for indexMaxHeight outside 1 to kMaxIndexHeight, or for a tree in
    //       <path>.idx, or one a rebuild of it would build, taller than
    //       indexMaxHeight (a rebuild is refused before <path>.idx is written),
    //       IoError "<path>: the store is open in another handle or process",
    //       IoError "<path>.idx: not a regular file" for a symlink or other
    //       non-regular index file,
    //       Corruption naming the file and page for a page that is still bad
    //       after replay, a page LSN at or above the log's next LSN, user ids
    //       that are not 0..n-1 in file order, or a friendship that names an
    //       unknown user or appears twice; Corruption or UnsupportedFormat
    //       naming <path>.idx for a damaged index page or index meta; and
    //       every loadUsers error. lastRecovery().indexRebuilt is 1 when
    //       <path>.idx was rebuilt from the records
    static Result<std::unique_ptr<DurableStore>> open(const std::string& path,
                                                      DurableOptions options = {});

    // A store and the rows its open read.
    struct OpenedStore {
        std::unique_ptr<DurableStore> store;
        std::vector<UserRow> rows;
    };
    // post: what open returns, and rows equal to what readAll returns right
    //       after open, taken from the pass over the data pages that open
    //       already makes, so a caller that needs every row reads each page
    //       once
    static Result<OpenedStore> openWithRows(const std::string& path,
                                            DurableOptions options = {});

    DurableStore(OpenKey, std::string path, DurableOptions options);
    DurableStore(const DurableStore&) = delete;
    DurableStore& operator=(const DurableStore&) = delete;
    DurableStore(DurableStore&&) = delete;
    DurableStore& operator=(DurableStore&&) = delete;
    ~DurableStore() = default;

    // pre: row.id == userCount() and row.friends is empty
    // post: Ok once the user's record is durable; InvalidArgument or
    //       RecordTooLarge before anything is written, including
    //       InvalidArgument "<path>.idx: the users index is full" when the
    //       users tree is at indexMaxHeight with no free root entry
    Status addUser(const UserRow& row);

    // post: Ok once the missing directions of the friendship (a, b) and (b, a)
    //       are durable; InvalidArgument for an unknown id, a == b or a
    //       friendship whose two directions both exist, and InvalidArgument
    //       "<path>.idx: the friendships index is full" when that tree is at
    //       indexMaxHeight with fewer free root entries than the directions
    //       to insert, all before anything is written
    Status addFriendship(std::uint64_t a, std::uint64_t b);

    // post: Ok once the removal of the present directions is durable;
    //       InvalidArgument for an unknown id or when neither direction exists.
    //       The last friendship record moves into the freed slot, so the
    //       friend order of one user may change.
    Status removeFriendship(std::uint64_t a, std::uint64_t b);

    // post: every op durable in one log group, or none of them: each op is
    //       checked against the state the ops before it leave, and the group
    //       is written in records of at most kWalMaxImages images, each synced
    //       before the next, with no pool frame changed until the closing
    //       record is synced. An empty ops writes nothing and returns Ok.
    //       Errors before anything is written leave the store usable:
    //       InvalidArgument "<path>: change <i>: <reason>" for an op the
    //       single-change call would refuse, InvalidArgument "a transaction
    //       touches more than <n> data pages" or "... index pages" when the
    //       group touches more pages than its pool's frames minus
    //       kTxnFrameReserve (exactly that many commits). An I/O error while
    //       the pool frames of new pages are claimed, or after the first
    //       record is written and before the closing one is synced, poisons
    //       the store, as for a single change; nothing fails once the closing
    //       record is synced. An IoError once the closing record is written
    //       (a failed sync of it, or a crash point after it) can still mean
    //       committed: the record may be durable, and the next open then
    //       replays the whole group, so a caller must reopen and read before
    //       retrying the ops.
    Status applyBatch(std::span<const BatchOp> ops);

    // post: what the last applyBatch that returned Ok wrote; all zero before
    //       the first
    BatchStats lastBatch() const;

    // Replication. A leader ships its closed log groups and, when a follower
    // is too far behind, a copy of its data file; a follower applies them
    // through the recovery path every open already runs.

    // post: WriteAheadLog::readShippable of this store's log
    Result<Shippable> shipRecords(Lsn from, std::size_t maxBytes);

    struct DataSnapshot {
        // Every data page, page 0 first, as the pool holds it now.
        std::string bytes;
        // The log's next LSN when the pages were read: the snapshot holds
        // every change below it.
        Lsn nextLsn = 0;
    };
    // post: the committed state of the data file, read page by page through
    //       the data pool under the shared latch, so dirty pages a checkpoint
    //       has not written yet are included; the index is not shipped,
    //       because a follower rebuilds it from the records
    Result<DataSnapshot> snapshotData();

    // post: the records of bytes, whole closed groups from shipRecords
    //       starting at nextLsn(), are in this store's log, each record
    //       synced before the next is written so a crash leaves at most the
    //       last written one torn, replayed
    //       into the data file and the log reset, the pools and the
    //       in-memory index reopened as open does and rowsOut, when set,
    //       holding every row; <path>.idx is removed first and rebuilt at the
    //       reopen, so the leader's index images are never replayed over this
    //       store's own index. InvalidArgument with nothing written when the
    //       last record still carries kWalRecordMore; the record errors of
    //       WriteAheadLog::appendRaw for any record of the batch, and
    //       Corruption for a data image more than one page past the end of
    //       the data file as the batch grows it, the error redo would give,
    //       both checked for every record before the store changes, so they
    //       too leave the store unchanged. Any later error poisons the store
    Status applyShipped(std::string_view bytes, std::vector<UserRow>* rowsOut = nullptr);

    // pre: snapshotPath names a file in the store's directory holding a data
    //      file that snapshotData produced
    // post: the store is the snapshot with a fresh log at nextLsn and a
    //       rebuilt index, rowsOut, when set, holding every row; the
    //       snapshot is synced and checked before anything is replaced, and
    //       every crash point leaves either the old or the new data file with
    //       a log that starts after its largest page LSN
    Status installSnapshot(const std::string& snapshotPath, Lsn nextLsn,
                           std::vector<UserRow>* rowsOut = nullptr);

    // post: the LSN the next log record gets; 0 while closed
    Lsn nextLsn() const;

    // post: Ok while the store takes writes; otherwise the refusal a write
    //       gets, as after close or a failure that poisoned the store
    Status writeRefusal() const;

    // post: the store holds exactly rows, written as a fresh snapshot after a
    //       checkpoint and swapped in by rename; InvalidArgument when the ids
    //       are not 0..n-1, a friend id is unknown, a user lists itself or a
    //       friend twice, InvalidArgument naming <path>.idx when the index of
    //       rows would be taller than indexMaxHeight, RecordTooLarge for a long
    //       name, all before anything is written
    Status replaceAll(const std::vector<UserRow>& rows);

    // post: every dirty page is in the synced data file or the synced index
    //       file and the log is reset by an atomic replace to start at the
    //       next LSN
    Status checkpoint();

    // post: checkpoints, then releases the files and the lock; later calls
    //       return InvalidArgument "<path>: the store is closed"
    Status close();

    // post: every row in file order, read through the buffer pool
    Result<std::vector<UserRow>> readAll();

    // Lookups. A closed or poisoned store returns the error readAll returns.
    // post: the user with its fields and friends left empty, or nothing for
    //       an unknown id; an Index lookup reads at most one data page
    Result<std::optional<UserRow>> findUser(std::uint64_t id, LookupPath path = LookupPath::Index);
    // post: the friend ids of id in ascending order, empty for an unknown id
    Result<std::vector<std::uint64_t>> friendsOf(std::uint64_t id,
                                                 LookupPath path = LookupPath::Index);
    // post: whether the directed friendship record (userId, friendId) exists
    Result<bool> isFriend(std::uint64_t userId, std::uint64_t friendId,
                          LookupPath path = LookupPath::Index);

    // post: Ok when both trees pass BTree::verify and hold exactly the
    //       records read through the data pool (users id -> location, every
    //       friendship key) and the index meta holds the data meta counts,
    //       data page 0's LSN and the record digest of the records; a
    //       difference is Corruption naming <path>.idx and the first key or
    //       page that differs. A meta page of another format version or page
    //       size is UnsupportedFormat. A refused handle and a failed read
    //       return their own status, which need not be Corruption or name
    //       <path>.idx
    Status verifyIndex();

    struct PoolStats {
        BufferPool::Stats data;
        BufferPool::Stats index;
    };
    // post: the counters of both pools; zero while the store is closed
    PoolStats poolStats() const;
    // post: pages in <path>.idx, 0 while the store is closed
    std::uint64_t indexPageCount() const;

    std::uint64_t userCount() const;
    std::uint64_t friendRecordCount() const;
    std::uint64_t logRecordCount() const;
    // post: what the replay at open did, all counters zero when the log held
    //       nothing, and whether open rebuilt <path>.idx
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

    // post: open's checks of options, or InvalidArgument naming path
    static Status checkOptions(const std::string& path, const DurableOptions& options);
    // post: the files locked, recovered and loaded; rowsOut, when set,
    //       receives the rows the load read
    Status openFiles(std::vector<UserRow>* rowsOut);
    // post: lock_ holds the flock on the file at lockPath, lockCreated set
    //       when this open created that file
    Status lockStore(const std::string& lockPath, bool& lockCreated);
    // post: the data file and the log open, the index file opened when
    //       present, recovery run and a version 1 log reset
    Status openLogAndRecover();
    // post: NotFound "<path>: no store at this path" when no data file and
    //       no log record is there, Corruption when the data file is gone but
    //       the log holds records, Ok when the data file exists
    Status refuseMissingStore() const;
    // pre: lock_ holds the flock on the file <path>.lock named when it was
    //      taken; lockCreated says this open created that file
    Status prepareFiles(bool lockCreated);
    // pre: lock_ holds the flock on the <path>.lock this open created
    // post: that file unlinked when the path still names it, lock_ released
    Status dropCreatedLock();
    Status openIndexFile();
    Status recoverIfNeeded();
    // post: the data pool and the in-memory map are built; with withIndex the
    //       index file is loaded, or rebuilt when missing or bound to other
    //       records, and the result says whether it was rebuilt; rowsOut, when
    //       set, receives the rows read once the index check used them
    Result<bool> openPoolAndIndex(bool withIndex, std::vector<UserRow>* rowsOut = nullptr);
    Status buildIndex(const StoreContents& contents);
    Result<bool> loadOrRebuildIndex(const StoreContents& contents);
    Status rebuildIndexFile(const StoreContents& contents, Lsn dataMetaLsn);
    Status loadIndexMeta();

    Status refuseWrite() const;
    Status validateUserRow(const UserRow& row) const;
    Status validateRows(const std::vector<UserRow>& rows) const;
    Status checkUser(std::uint64_t id) const;
    bool hasFriendship(std::uint64_t userId, std::uint64_t friendId) const;
    // post: InvalidArgument "<path>.idx: the <kind> index is full" when the
    //       tree is at indexMaxHeight with fewer than inserts free root entries
    Status refuseFullIndex(TreeKind kind, std::uint16_t inserts);
    Status checkpointIfDue();
    // pre: latch_ held alone
    // post: what checkpoint returns; close calls it so the latch is taken once
    Status checkpointUnlocked();

    // post: build changes scratch copies only; the op is committed when build
    //       returns Ok, and any failure of either poisons the store
    Status runMutation(const std::function<Status(PendingOp&)>& build);
    Result<bool> recordFits(PendingOp& op, PageId id, std::size_t recordBytes);
    Status writeUser(PendingOp& op, const UserRow& row);
    Result<RecordLocation> insertIntoNewUserPage(PendingOp& op, std::span<const std::byte> record);
    // pre: first is the scratch copy of the first friend page
    // post: its records are on a new page at the end of the file and indexed
    //       there; an empty first friend page is just dropped from the list
    Status relocateFirstFriendPage(PendingOp& op, ConstPageSpan first);
    Status appendFriendRecord(PendingOp& op, std::uint64_t userId, std::uint64_t friendId);
    // post: the directions of (a, b) not yet stored appended, then the meta
    //       counts written: the build of addFriendship
    Status addMissingDirections(PendingOp& op, std::uint64_t a, std::uint64_t b);
    // post: the stored directions of (a, b) removed, then the meta counts
    //       written: the build of removeFriendship
    Status removePresentDirections(PendingOp& op, std::uint64_t a, std::uint64_t b);
    Status removeFriendRecord(PendingOp& op, std::uint64_t userId, std::uint64_t friendId);
    Status eraseFriendFromIndex(PendingOp& op, std::uint64_t userId, std::uint64_t friendId);
    Status writeMetaCounts(PendingOp& op);
    // post: index page 0 of the op holds the op's tree roots and digest,
    //       bound to the LSN its record gets and to the data meta counts
    Status writeIndexMeta(PendingOp& op);
    std::optional<std::size_t> tailFriendPage() const;
    Status commit(PendingOp& op);

    // The in-memory index state a failed batch restores.
    struct IndexState;
    IndexState saveIndexState() const;
    void restoreIndexState(IndexState state);
    // post: InvalidArgument "<path>: change <i>: <reason>" for the first op
    //       the single-change call would refuse, checked against the state
    //       the earlier ops leave; nothing is touched
    Status validateBatch(std::span<const BatchOp> ops) const;
    struct BatchFriendships;
    // post: the reason addUser would refuse row when users users exist,
    //       without the path; empty when it would not
    std::string addUserRefusal(const UserRow& row, std::uint64_t users) const;
    // post: the reason the friendship change would be refused against the
    //       stored friendships and those seen in the batch; empty otherwise
    std::string friendChangeRefusal(const BatchOp& change, std::uint64_t users,
                                    const BatchFriendships& seen) const;
    // post: the refusal of a batch that is invalid, would overfill an index
    //       or fails the due checkpoint; nothing is built
    Status checkBatchFits(std::span<const BatchOp> ops);
    // post: the batch built and committed as one group; a refused build
    //       restores the in-memory index, a failed commit poisons the store
    Status buildAndCommitBatch(std::span<const BatchOp> ops);
    Status buildBatchOp(PendingOp& op, const BatchOp& change);
    // post: what commit does, for a group of one or more records
    Result<BatchStats> commitGroup(PendingOp& op);

    // pre: latch_ held alone; the log is reset and its records are applied
    // post: the pools and the in-memory index reopened on the files as open
    //       opens them, with <path>.idx loaded or rebuilt
    Status reopenAfterApply(std::vector<UserRow>* rowsOut);
    Status applyShippedUnlocked(std::string_view bytes, const std::vector<ShippedRecord>& records,
                                std::vector<UserRow>* rowsOut);
    Status appendShipped(std::string_view bytes, const std::vector<ShippedRecord>& records);
    Status replayShipped();
    Status installSnapshotUnlocked(const std::string& snapshotPath, Lsn nextLsn,
                                   std::vector<UserRow>* rowsOut);

    Status runCheckpoint();
    Status resetLog();
    Status reopenData(bool withIndex);
    void releaseFiles();

    Result<std::optional<UserRow>> findUserByIndex(std::uint64_t id);
    Result<std::optional<UserRow>> findUserByScan(std::uint64_t id);
    Result<std::vector<std::uint64_t>> friendsOfByIndex(std::uint64_t id);
    Result<bool> isFriendByIndex(std::uint64_t userId, std::uint64_t friendId);
    Result<std::vector<std::uint64_t>> friendsOfByScan(std::uint64_t id);
    Result<bool> isFriendByScan(std::uint64_t userId, std::uint64_t friendId);
    // post: visit is called for each friendship record in file order until
    //       it returns false
    Status scanFriendRecords(const std::function<bool(std::uint64_t, std::uint64_t)>& visit);
    Status checkIndexHeights() const;
    // post: cause with "<path>.idx: " in front unless its message already
    //       names a file of this store; tree errors name only the page
    Status indexError(const Status& cause) const;
    Status crashAt(CrashPoint point) const;
    Status poison(Status cause);

    std::string path_;
    std::string walPath_;
    std::string indexPath_;
    DurableOptions options_;
    RecoveryReport lastRecovery_;
    UniqueFd lock_;
    // Declared before the pools so each pool, which points at its file and
    // the log, goes first. indexDisk_ has first id kIndexPageFlag.
    std::optional<DiskManager> disk_;
    std::optional<DiskManager> indexDisk_;
    std::optional<WriteAheadLog> log_;
    std::optional<BufferPool> pool_;
    std::optional<BufferPool> indexPool_;
    // The meta of <path>.idx as the last committed mutation left it.
    IndexMeta indexMeta_;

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
    BatchStats lastBatch_;

    // Taken by every public method except path and lastRecovery; no public
    // method calls another one, because the latch is not reentrant.
    mutable SharedLatch latch_;
};

}  // namespace graphstore::storage

#endif
