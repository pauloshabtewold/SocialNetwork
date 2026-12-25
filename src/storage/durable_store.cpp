#include "storage/durable_store.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <unordered_set>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>

#include "storage/slotted_page.h"

// Open, recovery, the log-first mutation protocol, checkpoints and the
// whole-store replace of the durable store; the contract is in
// durable_store.h.

namespace graphstore::storage {

namespace {

FriendRecordLocation decodeFriendRecord(std::span<const std::byte> record, RecordLocation at) {
    return {getU64(record, 0), getU64(record, 8), at};
}

bool isIndexPageType(PageType type) {
    return type == PageType::IndexMeta || type == PageType::IndexInternal ||
           type == PageType::IndexLeaf;
}

std::string treeName(TreeKind kind) {
    return kind == TreeKind::Users ? "users" : "friendships";
}

CrashPoint snapshotCrashPoint(SnapshotStep step) {
    switch (step) {
        case SnapshotStep::TempSynced: return CrashPoint::ReplaceAfterSnapshotTempSync;
        case SnapshotStep::IndexRemoved: return CrashPoint::ReplaceAfterIndexRemove;
        case SnapshotStep::Renamed: return CrashPoint::ReplaceAfterSnapshotRename;
    }
    return CrashPoint::None;
}

std::string pairText(std::uint64_t userId, std::uint64_t friendId) {
    return std::to_string(userId) + "-" + std::to_string(friendId);
}

// post: true when the record has the user record shape decodeUserRecord
//       accepts; a scan decodes only the record it looks for and the
//       malformed ones, so it reports the same errors without building every
//       name
bool userRecordShapeOk(std::span<const std::byte> record) {
    return record.size() >= kUserRecordFixedBytes &&
           getU32(record, 24) == record.size() - kUserRecordFixedBytes;
}

Status recordReadError(const std::string& path, PageId page, const Status& cause) {
    return Status(cause.code(), path + ": page " + std::to_string(page) + ": " + cause.message());
}

}  // namespace

std::string_view crashPointName(CrashPoint point) {
    switch (point) {
        case CrashPoint::None: return "None";
        case CrashPoint::OpAfterWalWrite: return "OpAfterWalWrite";
        case CrashPoint::OpAfterWalSync: return "OpAfterWalSync";
        case CrashPoint::CheckpointAfterFlush: return "CheckpointAfterFlush";
        case CrashPoint::CheckpointAfterDataSync: return "CheckpointAfterDataSync";
        case CrashPoint::CheckpointAfterWalTempSync: return "CheckpointAfterWalTempSync";
        case CrashPoint::CheckpointAfterWalRename: return "CheckpointAfterWalRename";
        case CrashPoint::ReplaceAfterCheckpoint: return "ReplaceAfterCheckpoint";
        case CrashPoint::ReplaceAfterSnapshotTempSync: return "ReplaceAfterSnapshotTempSync";
        case CrashPoint::ReplaceAfterSnapshotRename: return "ReplaceAfterSnapshotRename";
        case CrashPoint::RecoveryAfterReplay: return "RecoveryAfterReplay";
        case CrashPoint::RecoveryAfterDataSync: return "RecoveryAfterDataSync";
        case CrashPoint::ReplaceAfterIndexRemove: return "ReplaceAfterIndexRemove";
        case CrashPoint::IndexBuildAfterTempSync: return "IndexBuildAfterTempSync";
        case CrashPoint::IndexBuildAfterRename: return "IndexBuildAfterRename";
    }
    return "Unknown";
}

// The pages one mutation touches: each is pinned in its pool (data pages in
// the data pool, index pages in the index pool) and changed only in a scratch
// copy, so a failed append or sync leaves both pools untouched. Data and index
// pages are counted against their own caps, reserved up front so the scratch
// spans handed out stay valid for the whole mutation. As the NodeAccess of
// the B+ tree it lets a tree change see its own earlier node changes, and it
// carries the index meta the mutation builds.
class DurableStore::PendingOp : public NodeAccess {
public:
    struct Touched {
        PageGuard guard;
        PageImage image;
    };

    PendingOp(BufferPool& data, BufferPool& index, const IndexMeta& meta)
        : data_(data), index_(index), meta_(meta) {
        pages_.reserve(kWalMaxImages);
    }

    // post: the scratch copy of page id, the same one when id is touched again
    Result<PageSpan> touch(PageId id) {
        if (std::optional<PageSpan> found = find(id)) {
            return *found;
        }
        const bool indexPage = isIndexPageId(id);
        const Status room = checkRoom(indexPage);
        if (!room.ok()) {
            return room;
        }
        Result<PageGuard> fetched = poolFor(indexPage).fetchPage(id);
        if (!fetched.ok()) {
            return fetched.status();
        }
        return keep(std::move(fetched).value(), indexPage);
    }

    // post: the scratch copy of a fresh page of type at the end of its file
    Result<PageSpan> touchNew(PageType type) {
        const bool indexPage = isIndexPageType(type);
        const Status room = checkRoom(indexPage);
        if (!room.ok()) {
            return room;
        }
        Result<PageGuard> created = poolFor(indexPage).newPage(type);
        if (!created.ok()) {
            return created.status();
        }
        return keep(std::move(created).value(), indexPage);
    }

    std::optional<PageSpan> find(PageId id) {
        for (Touched& page : pages_) {
            if (page.image.id == id) {
                return PageSpan(page.image.bytes);
            }
        }
        return std::nullopt;
    }

    std::vector<Touched>& pages() { return pages_; }
    IndexMeta& meta() { return meta_; }

    Status read(PageId id, PageSpan out) override {
        if (std::optional<PageSpan> found = find(id)) {
            std::ranges::copy(*found, out.begin());
            return Status::okStatus();
        }
        Result<PageGuard> fetched = poolFor(isIndexPageId(id)).fetchPage(id);
        if (!fetched.ok()) {
            return fetched.status();
        }
        std::ranges::copy(fetched.value().constData(), out.begin());
        return Status::okStatus();
    }

    Result<PageSpan> modify(PageId id) override { return touch(id); }

    Result<PageSpan> create(PageType type) override { return touchNew(type); }

private:
    BufferPool& poolFor(bool indexPage) { return indexPage ? index_ : data_; }

    Status checkRoom(bool indexPage) const {
        const std::size_t used = indexPage ? indexPages_ : dataPages_;
        const std::size_t cap = indexPage ? kMaxIndexImages : kMaxDataImages;
        if (used == cap) {
            return Status(StatusCode::InvalidArgument,
                          "a mutation touches more than " + std::to_string(cap) +
                              (indexPage ? " index pages" : " data pages"));
        }
        return Status::okStatus();
    }

    PageSpan keep(PageGuard guard, bool indexPage) {
        ++(indexPage ? indexPages_ : dataPages_);
        PageImage image;
        image.id = guard.pageId();
        std::ranges::copy(guard.constData(), image.bytes.begin());
        pages_.push_back({std::move(guard), image});
        return PageSpan(pages_.back().image.bytes);
    }

    BufferPool& data_;
    BufferPool& index_;
    IndexMeta meta_;
    std::vector<Touched> pages_;
    std::size_t dataPages_ = 0;
    std::size_t indexPages_ = 0;
};

std::size_t DurableStore::FriendKeyHash::operator()(const FriendKey& key) const {
    const std::size_t a = std::hash<std::uint64_t>{}(key.userId);
    const std::size_t b = std::hash<std::uint64_t>{}(key.friendId);
    // Boost's hash_combine mixing step.
    return a ^ (b + 0x9e3779b9u + (a << 6) + (a >> 2));
}

DurableStore::DurableStore(OpenKey, std::string path, DurableOptions options)
    : path_(std::move(path)),
      walPath_(walPathFor(path_)),
      indexPath_(indexPathFor(path_)),
      options_(options) {}

Result<std::unique_ptr<DurableStore>> DurableStore::open(const std::string& path,
                                                         DurableOptions options) {
    // A mutation pins every page it touches at once, so a pool with fewer
    // frames than the largest record could fail a pin halfway.
    if (options.cacheBytes / kPageSize < kMaxDataImages) {
        return Status(StatusCode::InvalidArgument,
                      path + ": a durable store needs a cache of at least " +
                          std::to_string(kMaxDataImages) + " pages, not " +
                          std::to_string(options.cacheBytes) + " bytes");
    }
    if (options.indexCacheBytes / kPageSize < kMaxIndexImages) {
        return Status(StatusCode::InvalidArgument,
                      path + ": a durable store needs an index cache of at least " +
                          std::to_string(kMaxIndexImages) + " pages, not " +
                          std::to_string(options.indexCacheBytes) + " bytes");
    }
    if (options.indexMaxHeight == 0 || options.indexMaxHeight > kMaxIndexHeight) {
        return Status(StatusCode::InvalidArgument,
                      path + ": indexMaxHeight must be 1 to " + std::to_string(kMaxIndexHeight) +
                          ", not " + std::to_string(options.indexMaxHeight));
    }
    auto store = std::make_unique<DurableStore>(OpenKey{}, path, options);
    const Status opened = store->openFiles();
    if (!opened.ok()) {
        return opened;
    }
    return store;
}

Status DurableStore::openFiles() {
    // flock ties the lock to the open file description, and process exit
    // closes every descriptor, so a kill -9 never leaves a stale lock. The
    // lock file is never renamed, unlike the data file and the log.
    const std::string lockPath = path_ + ".lock";
    Result<UniqueFd> lock = openRegularFile(lockPath, O_CREAT | O_RDWR);
    if (!lock.ok()) {
        return lock.status();
    }
    if (::flock(lock.value().get(), LOCK_EX | LOCK_NB) != 0) {
        const int err = errno;
        if (err == EWOULDBLOCK) {
            return Status(StatusCode::IoError,
                          path_ + ": the store is open in another handle or process");
        }
        return Status(StatusCode::IoError, lockPath + ": cannot lock: " + errnoText(err));
    }
    lock_ = std::move(lock).value();

    Status status = prepareFiles();
    if (!status.ok()) {
        return status;
    }
    Result<DiskManager> disk = DiskManager::openForRecovery(path_);
    if (!disk.ok()) {
        return disk.status();
    }
    disk_.emplace(std::move(disk).value());
    Result<WriteAheadLog> log = WriteAheadLog::open(walPath_);
    if (!log.ok()) {
        return log.status();
    }
    log_.emplace(std::move(log).value());
    status = openIndexFile();
    if (status.ok()) {
        status = recoverIfNeeded();
    }
    if (!status.ok()) {
        return status;
    }
    Result<bool> opened = openPoolAndIndex(true);
    if (!opened.ok()) {
        return opened.status();
    }
    lastRecovery_.indexRebuilt = opened.value() ? 1 : 0;
    return Status::okStatus();
}

// A missing index file is not an error: redo then skips index images and the
// index is rebuilt from the records after replay.
Status DurableStore::openIndexFile() {
    const Status regular = refuseNonRegularPath(indexPath_);
    if (!regular.ok() || !pathExists(indexPath_)) {
        return regular;
    }
    Result<DiskManager> index = DiskManager::openForRecovery(indexPath_, kIndexPageFlag);
    if (!index.ok()) {
        return index.status();
    }
    indexDisk_.emplace(std::move(index).value());
    return Status::okStatus();
}

Status DurableStore::prepareFiles() {
    const Status regular = refuseNonRegularPath(path_);
    if (!regular.ok()) {
        return regular;
    }
    if (!pathExists(path_)) {
        if (logFileHasRecords(walPath_)) {
            return Status(StatusCode::Corruption, path_ + ": the data file is missing but " +
                                                      walPath_ + " holds log records");
        }
        const Status created = writeSnapshotAtomically(path_, {}, options_.cacheBytes);
        if (!created.ok()) {
            return created;
        }
        return WriteAheadLog::createAtomically(walPath_, 1);
    }
    if (pathExists(walPath_)) {
        return Status::okStatus();
    }
    // A store written by saveUsers: its log starts after the largest page LSN
    // in the file, so no later record can be skipped as already applied.
    Result<DiskManager> disk = DiskManager::openReadOnly(path_);
    if (!disk.ok()) {
        return disk.status();
    }
    BufferPool pool(disk.value(), options_.cacheBytes);
    Result<StoreContents> contents = readStoreContents(pool, disk.value().pageCount(), path_);
    if (!contents.ok()) {
        return contents.status();
    }
    return WriteAheadLog::createAtomically(walPath_, contents.value().maxPageLsn + 1);
}

Status DurableStore::recoverIfNeeded() {
    if (log_->recordCount() == 0 && log_->tornBytesCut() == 0) {
        return Status::okStatus();
    }
    Result<RecoveryReport> report =
        recoverStore(*disk_, indexDisk_ ? &*indexDisk_ : nullptr, *log_);
    if (!report.ok()) {
        return report.status();
    }
    lastRecovery_ = report.value();
    Status status = crashAt(CrashPoint::RecoveryAfterReplay);
    if (!status.ok()) {
        return status;
    }
    // recoverStore has already synced the data file.
    status = crashAt(CrashPoint::RecoveryAfterDataSync);
    if (!status.ok()) {
        return status;
    }
    return resetLog();
}

Result<bool> DurableStore::openPoolAndIndex(bool withIndex) {
    pool_.emplace(*disk_, options_.cacheBytes);
    pool_->attachLog(*log_);
    Result<StoreContents> contents = readStoreContents(*pool_, disk_->pageCount(), path_);
    if (!contents.ok()) {
        return contents.status();
    }
    const Status built = buildIndex(contents.value());
    if (!built.ok()) {
        return built;
    }
    if (!withIndex) {
        return false;
    }
    return loadOrRebuildIndex(contents.value());
}

// The records are authoritative and the index is derived, so an index that
// is absent or bound to other records (an old store, a copied data file, a
// write by a binary that keeps no index) is rebuilt with no data loss. A
// damaged index page or meta is an error: rebuilding over it would hide disk
// damage the data path reports as Corruption.
Result<bool> DurableStore::loadOrRebuildIndex(const StoreContents& contents) {
    Result<Lsn> dataLsn = dataMetaLsn();
    if (!dataLsn.ok()) {
        return dataLsn.status();
    }
    if (indexDisk_) {
        indexPool_.emplace(*indexDisk_, options_.indexCacheBytes);
        indexPool_->attachLog(*log_);
        const Status loaded = loadIndexMeta();
        if (!loaded.ok()) {
            return loaded;
        }
        const bool bound = indexMeta_.boundDataLsn == dataLsn.value() &&
                           indexMeta_.userCount == contents.rows.size() &&
                           indexMeta_.friendCount == contents.friendLocations.size() &&
                           indexMeta_.recordDigest == recordDigest(contents);
        if (bound) {
            const Status heights = checkIndexHeights();
            if (!heights.ok()) {
                return heights;
            }
            return false;
        }
    }
    Status status = rebuildIndexFile(contents, dataLsn.value());
    if (status.ok()) {
        status = checkIndexHeights();
    }
    if (!status.ok()) {
        return status;
    }
    return true;
}

Status DurableStore::rebuildIndexFile(const StoreContents& contents, Lsn dataMetaLsn) {
    indexPool_.reset();
    indexDisk_.reset();
    Status status = buildIndexFile(path_, contents, dataMetaLsn, options_.indexCacheBytes,
                                   [this](IndexBuildStep step) {
                                       return crashAt(step == IndexBuildStep::TempSynced
                                                          ? CrashPoint::IndexBuildAfterTempSync
                                                          : CrashPoint::IndexBuildAfterRename);
                                   });
    if (!status.ok()) {
        return status;
    }
    Result<DiskManager> index = DiskManager::openReadWrite(indexPath_, kIndexPageFlag);
    if (!index.ok()) {
        return index.status();
    }
    indexDisk_.emplace(std::move(index).value());
    indexPool_.emplace(*indexDisk_, options_.indexCacheBytes);
    indexPool_->attachLog(*log_);
    return loadIndexMeta();
}

Status DurableStore::loadIndexMeta() {
    Result<PageGuard> page = indexPool_->fetchPage(indexPageId(0));
    if (!page.ok()) {
        return page.status();
    }
    Result<IndexMeta> meta = decodeIndexMeta(page.value().constData(), indexPath_);
    if (!meta.ok()) {
        return meta.status();
    }
    indexMeta_ = meta.value();
    return Status::okStatus();
}

// post: the LSN of data page 0, which every mutation rewrites, so it is the
//       LSN of the last mutation the data file holds
Result<Lsn> DurableStore::dataMetaLsn() {
    Result<PageGuard> page = pool_->fetchPage(0);
    if (!page.ok()) {
        return page.status();
    }
    return pageLsn(page.value().constData());
}

Status DurableStore::checkIndexHeights() const {
    for (const auto& [kind, root] : {std::pair{TreeKind::Users, indexMeta_.users},
                                     std::pair{TreeKind::Friends, indexMeta_.friends}}) {
        if (root.height > options_.indexMaxHeight) {
            return Status(StatusCode::InvalidArgument,
                          indexPath_ + ": the " + treeName(kind) + " index has height " +
                              std::to_string(root.height) + ", above indexMaxHeight " +
                              std::to_string(options_.indexMaxHeight));
        }
    }
    return Status::okStatus();
}

Status DurableStore::indexError(const Status& cause) const {
    if (cause.ok() || cause.message().starts_with(path_)) {
        return cause;
    }
    return Status(cause.code(), indexPath_ + ": " + cause.message());
}

Status DurableStore::buildIndex(const StoreContents& contents) {
    // A page LSN ahead of the log means the log was lost or swapped; later
    // records would then be skipped as already applied and lose data.
    if (contents.maxPageLsn >= log_->nextLsn()) {
        return Status(StatusCode::Corruption,
                      path_ + ": page " + std::to_string(contents.maxPageLsnPage) +
                          " carries LSN " + std::to_string(contents.maxPageLsn) +
                          ", at or above the next LSN " + std::to_string(log_->nextLsn()) +
                          " of " + walPath_);
    }
    const std::uint64_t users = contents.rows.size();
    for (std::uint64_t i = 0; i < users; ++i) {
        if (contents.rows[i].id != i) {
            return Status(StatusCode::Corruption,
                          path_ + ": user record " + std::to_string(i) + " holds id " +
                              std::to_string(contents.rows[i].id) +
                              "; a durable store needs ids 0..n-1 in file order");
        }
    }
    userPages_ = contents.userPages;
    friendPages_.clear();
    std::unordered_map<PageId, std::size_t> friendPageIndex;
    for (PageId id : contents.friendPages) {
        friendPageIndex.emplace(id, friendPages_.size());
        friendPages_.push_back({id, 0});
    }
    friendIndex_.clear();
    for (const FriendRecordLocation& location : contents.friendLocations) {
        const std::string pair =
            std::to_string(location.userId) + "-" + std::to_string(location.friendId);
        if (location.friendId >= users) {
            return Status(StatusCode::Corruption,
                          path_ + ": friendship " + pair + " names an unknown user");
        }
        if (!friendIndex_.emplace(FriendKey{location.userId, location.friendId}, location.at)
                 .second) {
            return Status(StatusCode::Corruption, path_ + ": friendship " + pair + " appears twice");
        }
        ++friendPages_[friendPageIndex.at(location.at.page)].slots;
    }
    userCount_ = users;
    friendRecordCount_ = contents.friendLocations.size();
    return Status::okStatus();
}

Status DurableStore::refuseWrite() const {
    if (closed_) {
        return Status(StatusCode::InvalidArgument, path_ + ": the store is closed");
    }
    if (firstError_) {
        return Status(StatusCode::IoError,
                      path_ + ": the store refuses writes after an earlier failure: " +
                          *firstError_);
    }
    return Status::okStatus();
}

Status DurableStore::validateUserRow(const UserRow& row) const {
    if (row.id != userCount_) {
        return Status(StatusCode::InvalidArgument,
                      path_ + ": user id " + std::to_string(row.id) + " is not the next id " +
                          std::to_string(userCount_));
    }
    if (!row.friends.empty()) {
        return Status(StatusCode::InvalidArgument,
                      path_ + ": user " + std::to_string(row.id) +
                          ": a new user has no friends; add them with addFriendship");
    }
    return checkRecordSizes(path_, {row});
}

Status DurableStore::validateRows(const std::vector<UserRow>& rows) const {
    for (std::uint64_t i = 0; i < rows.size(); ++i) {
        if (rows[i].id != i) {
            return Status(StatusCode::InvalidArgument,
                          path_ + ": row " + std::to_string(i) + " holds user id " +
                              std::to_string(rows[i].id) + "; ids must be 0..n-1 in order");
        }
    }
    const Status sizes = checkRecordSizes(path_, rows);
    if (!sizes.ok()) {
        return sizes;
    }
    for (const UserRow& row : rows) {
        std::unordered_set<std::uint64_t> seen;
        const std::string user = path_ + ": user " + std::to_string(row.id);
        for (std::uint64_t friendId : row.friends) {
            if (friendId >= rows.size()) {
                return Status(StatusCode::InvalidArgument,
                              user + " names unknown friend " + std::to_string(friendId));
            }
            if (friendId == row.id) {
                return Status(StatusCode::InvalidArgument, user + " lists itself as a friend");
            }
            if (!seen.insert(friendId).second) {
                return Status(StatusCode::InvalidArgument,
                              user + " lists friend " + std::to_string(friendId) + " twice");
            }
        }
    }
    return Status::okStatus();
}

Status DurableStore::checkUser(std::uint64_t id) const {
    if (id >= userCount_) {
        return Status(StatusCode::InvalidArgument, path_ + ": unknown user " + std::to_string(id));
    }
    return Status::okStatus();
}

bool DurableStore::hasFriendship(std::uint64_t userId, std::uint64_t friendId) const {
    return friendIndex_.contains(FriendKey{userId, friendId});
}

// Refused before anything is touched: with the root not full at the height
// cap, no insert of the mutation can split it, which keeps every mutation
// within kMaxIndexImages index pages and avoids a failure halfway through a
// mutation, which would poison the store.
Status DurableStore::refuseFullIndex(TreeKind kind, std::uint16_t inserts) {
    const TreeRoot& root = kind == TreeKind::Users ? indexMeta_.users : indexMeta_.friends;
    if (inserts == 0 || root.height < options_.indexMaxHeight) {
        return Status::okStatus();
    }
    PoolNodeReader reader(*indexPool_);
    Result<std::uint16_t> free =
        BTree(kind, options_.indexMaxHeight).freeRootEntries(reader, root);
    if (!free.ok()) {
        return indexError(free.status());
    }
    if (free.value() < inserts) {
        return Status(StatusCode::InvalidArgument,
                      indexPath_ + ": the " + treeName(kind) + " index is full");
    }
    return Status::okStatus();
}

Status DurableStore::checkpointIfDue() {
    if (log_->recordCount() < options_.checkpointRecords) {
        return Status::okStatus();
    }
    const Status checkpointed = runCheckpoint();
    return checkpointed.ok() ? checkpointed : poison(checkpointed);
}

Status DurableStore::addUser(const UserRow& row) {
    Status status = refuseWrite();
    if (status.ok()) {
        status = validateUserRow(row);
    }
    if (status.ok()) {
        status = refuseFullIndex(TreeKind::Users, 1);
    }
    if (status.ok()) {
        status = checkpointIfDue();
    }
    if (!status.ok()) {
        return status;
    }
    return runMutation([&](PendingOp& op) { return writeUser(op, row); });
}

Status DurableStore::addFriendship(std::uint64_t a, std::uint64_t b) {
    Status status = refuseWrite();
    if (status.ok()) {
        status = checkUser(a);
    }
    if (status.ok()) {
        status = checkUser(b);
    }
    if (status.ok() && a == b) {
        status = Status(StatusCode::InvalidArgument,
                        path_ + ": user " + std::to_string(a) + " cannot befriend itself");
    }
    if (status.ok() && hasFriendship(a, b) && hasFriendship(b, a)) {
        status = Status(StatusCode::InvalidArgument, path_ + ": friendship " + std::to_string(a) +
                                                         "-" + std::to_string(b) +
                                                         " already exists");
    }
    if (status.ok()) {
        const auto missing = static_cast<std::uint16_t>((hasFriendship(a, b) ? 0 : 1) +
                                                        (hasFriendship(b, a) ? 0 : 1));
        status = refuseFullIndex(TreeKind::Friends, missing);
    }
    if (status.ok()) {
        status = checkpointIfDue();
    }
    if (!status.ok()) {
        return status;
    }
    return runMutation([&](PendingOp& op) {
        for (const auto& [user, other] : {std::pair{a, b}, std::pair{b, a}}) {
            if (!hasFriendship(user, other)) {
                const Status appended = appendFriendRecord(op, user, other);
                if (!appended.ok()) {
                    return appended;
                }
            }
        }
        return writeMetaCounts(op);
    });
}

Status DurableStore::removeFriendship(std::uint64_t a, std::uint64_t b) {
    Status status = refuseWrite();
    if (status.ok()) {
        status = checkUser(a);
    }
    if (status.ok()) {
        status = checkUser(b);
    }
    if (status.ok() && !hasFriendship(a, b) && !hasFriendship(b, a)) {
        status = Status(StatusCode::InvalidArgument, path_ + ": friendship " + std::to_string(a) +
                                                         "-" + std::to_string(b) +
                                                         " does not exist");
    }
    if (status.ok()) {
        status = checkpointIfDue();
    }
    if (!status.ok()) {
        return status;
    }
    return runMutation([&](PendingOp& op) {
        for (const auto& [user, other] : {std::pair{a, b}, std::pair{b, a}}) {
            if (hasFriendship(user, other)) {
                const Status removed = removeFriendRecord(op, user, other);
                if (!removed.ok()) {
                    return removed;
                }
            }
            if (a == b) {
                break;
            }
        }
        return writeMetaCounts(op);
    });
}

Status DurableStore::runMutation(const std::function<Status(PendingOp&)>& build) {
    // The index is updated while the scratch pages are built; a failure from
    // here on poisons the store, so a half-applied index is never used for a
    // later write.
    PendingOp op(*pool_, *indexPool_, indexMeta_);
    Status built = build(op);
    if (built.ok()) {
        built = writeIndexMeta(op);
    }
    if (!built.ok()) {
        return poison(built);
    }
    const Status committed = commit(op);
    if (!committed.ok()) {
        return poison(committed);
    }
    indexMeta_ = op.meta();
    return committed;
}

Result<bool> DurableStore::recordFits(PendingOp& op, PageId id, std::size_t recordBytes) {
    // A page this mutation already changed is judged by its scratch copy, not
    // by the stale frame in the pool.
    if (std::optional<PageSpan> scratch = op.find(id)) {
        return SlottedPage(*scratch).freeSpace() >= recordBytes + kSlotSize;
    }
    Result<PageGuard> fetched = pool_->fetchPage(id);
    if (!fetched.ok()) {
        return fetched.status();
    }
    return SlottedPage(fetched.value().data()).freeSpace() >= recordBytes + kSlotSize;
}

Status DurableStore::writeUser(PendingOp& op, const UserRow& row) {
    const std::vector<std::byte> record = encodeUserRecord(row);
    std::optional<RecordLocation> at;
    if (!userPages_.empty()) {
        Result<bool> fits = recordFits(op, userPages_.back(), record.size());
        if (!fits.ok()) {
            return fits.status();
        }
        if (fits.value()) {
            Result<PageSpan> last = op.touch(userPages_.back());
            if (!last.ok()) {
                return last.status();
            }
            Result<std::uint16_t> slot = SlottedPage(last.value()).insert(record);
            if (!slot.ok()) {
                return slot.status();
            }
            at = RecordLocation{userPages_.back(), slot.value()};
        }
    }
    if (!at) {
        Result<RecordLocation> placed = insertIntoNewUserPage(op, record);
        if (!placed.ok()) {
            return placed.status();
        }
        at = placed.value();
    }
    ++userCount_;
    // User records never move, so the users tree can hold their locations.
    IndexMeta& meta = op.meta();
    const Status indexed = BTree(TreeKind::Users, options_.indexMaxHeight)
                               .insert(op, meta.users, {row.id, 0}, encodeLocation(*at));
    if (!indexed.ok()) {
        return indexError(indexed);
    }
    meta.recordDigest += userDigestTerm(row.id, *at);
    return writeMetaCounts(op);
}

// User pages must stay before every friend page, so a new user page takes the
// id right after the last user page: the first friend page is copied to a new
// page at the end of the file and its slot is reformatted (an empty one is
// reformatted in place). One extra image keeps the version-1 page order.
Result<RecordLocation> DurableStore::insertIntoNewUserPage(PendingOp& op,
                                                           std::span<const std::byte> record) {
    const PageId newId = userPages_.empty() ? 1 : userPages_.back() + 1;
    Result<PageSpan> target = friendPages_.empty() ? op.touchNew(PageType::UserRecords)
                                                   : op.touch(friendPages_.front().id);
    if (!target.ok()) {
        return target.status();
    }
    if (pageId(target.value()) != newId) {
        return Status(StatusCode::Corruption,
                      path_ + ": page " + std::to_string(pageId(target.value())) +
                          " would hold users, but user pages end at page " +
                          std::to_string(newId - 1));
    }
    if (!friendPages_.empty()) {
        const Status moved = relocateFirstFriendPage(op, target.value());
        if (!moved.ok()) {
            return moved;
        }
    }
    initPage(target.value(), newId, PageType::UserRecords);
    SlottedPage::format(target.value());
    Result<std::uint16_t> slot = SlottedPage(target.value()).insert(record);
    if (!slot.ok()) {
        return slot.status();
    }
    userPages_.push_back(newId);
    return RecordLocation{newId, slot.value()};
}

Status DurableStore::relocateFirstFriendPage(PendingOp& op, ConstPageSpan first) {
    const std::uint16_t slots = friendPages_.front().slots;
    friendPages_.erase(friendPages_.begin());
    if (slots == 0) {
        return Status::okStatus();
    }
    Result<PageSpan> moved = op.touchNew(PageType::FriendRecords);
    if (!moved.ok()) {
        return moved.status();
    }
    const PageId movedId = pageId(moved.value());
    std::ranges::copy(first, moved.value().begin());
    setPageId(moved.value(), movedId);
    const SlottedPage copy(moved.value());
    for (std::uint16_t slot = 0; slot < slots; ++slot) {
        Result<std::span<const std::byte>> friendship = copy.read(slot);
        if (!friendship.ok()) {
            return friendship.status();
        }
        if (friendship.value().size() != kFriendRecordBytes) {
            return Status(StatusCode::Corruption, path_ + ": page " + std::to_string(movedId) +
                                                      ": malformed friendship record in slot " +
                                                      std::to_string(slot));
        }
        const FriendRecordLocation key = decodeFriendRecord(friendship.value(), {movedId, slot});
        friendIndex_[FriendKey{key.userId, key.friendId}] = key.at;
    }
    friendPages_.push_back({movedId, slots});
    return Status::okStatus();
}

// Friendship records append to the tail page (the last non-empty one), else
// the page after it, else a new page at the end.
Status DurableStore::appendFriendRecord(PendingOp& op, std::uint64_t userId,
                                        std::uint64_t friendId) {
    const auto record = encodeFriendRecord(userId, friendId);
    std::size_t index = 0;
    if (const std::optional<std::size_t> tail = tailFriendPage()) {
        Result<bool> fits = recordFits(op, friendPages_[*tail].id, record.size());
        if (!fits.ok()) {
            return fits.status();
        }
        index = fits.value() ? *tail : *tail + 1;
    }
    const bool fresh = index == friendPages_.size();
    Result<PageSpan> target = fresh ? op.touchNew(PageType::FriendRecords)
                                    : op.touch(friendPages_[index].id);
    if (!target.ok()) {
        return target.status();
    }
    if (fresh) {
        SlottedPage::format(target.value());
        friendPages_.push_back({pageId(target.value()), 0});
    }
    Result<std::uint16_t> slot = SlottedPage(target.value()).insert(record);
    if (!slot.ok()) {
        return slot.status();
    }
    FriendPage& page = friendPages_[index];
    ++page.slots;
    friendIndex_[FriendKey{userId, friendId}] = RecordLocation{page.id, slot.value()};
    ++friendRecordCount_;
    IndexMeta& meta = op.meta();
    const Status indexed = BTree(TreeKind::Friends, options_.indexMaxHeight)
                               .insert(op, meta.friends, {userId, friendId}, {});
    if (!indexed.ok()) {
        return indexError(indexed);
    }
    meta.recordDigest += friendDigestTerm(userId, friendId);
    return Status::okStatus();
}

// Swap-remove: the last friendship record of the tail page moves into the
// freed slot and the tail page drops its last slot, so a removal touches at
// most two record pages. An order-preserving delete would rewrite every later
// friend page.
Status DurableStore::removeFriendRecord(PendingOp& op, std::uint64_t userId,
                                        std::uint64_t friendId) {
    const FriendKey removed{userId, friendId};
    const RecordLocation at = friendIndex_.at(removed);
    const std::optional<std::size_t> tail = tailFriendPage();
    if (!tail) {
        return Status(StatusCode::Corruption, path_ + ": the friendship index has no tail page");
    }
    FriendPage& tailPage = friendPages_[*tail];
    const RecordLocation last{tailPage.id, static_cast<std::uint16_t>(tailPage.slots - 1)};
    Result<PageSpan> tailSpan = op.touch(tailPage.id);
    if (!tailSpan.ok()) {
        return tailSpan.status();
    }
    SlottedPage tailView(tailSpan.value());
    Result<std::span<const std::byte>> lastRecord = tailView.read(last.slot);
    if (!lastRecord.ok()) {
        return lastRecord.status();
    }
    std::array<std::byte, kFriendRecordBytes> moved{};
    if (lastRecord.value().size() != moved.size()) {
        return Status(StatusCode::Corruption, path_ + ": page " + std::to_string(last.page) +
                                                  ": malformed friendship record in slot " +
                                                  std::to_string(last.slot));
    }
    std::ranges::copy(lastRecord.value(), moved.begin());
    if (at != last) {
        Result<PageSpan> holder = op.touch(at.page);
        if (!holder.ok()) {
            return holder.status();
        }
        const Status overwritten = SlottedPage(holder.value()).overwrite(at.slot, moved);
        if (!overwritten.ok()) {
            return overwritten;
        }
        const FriendRecordLocation movedKey = decodeFriendRecord(moved, at);
        friendIndex_[FriendKey{movedKey.userId, movedKey.friendId}] = at;
    }
    const Status popped = tailView.popLast();
    if (!popped.ok()) {
        return popped;
    }
    --tailPage.slots;
    friendIndex_.erase(removed);
    --friendRecordCount_;
    return eraseFriendFromIndex(op, userId, friendId);
}

Status DurableStore::eraseFriendFromIndex(PendingOp& op, std::uint64_t userId,
                                          std::uint64_t friendId) {
    // The friendships tree holds keys only, so the swap-move in
    // removeFriendRecord changes no index page; only the removed key leaves
    // the tree.
    IndexMeta& meta = op.meta();
    Result<bool> erased = BTree(TreeKind::Friends, options_.indexMaxHeight)
                              .erase(op, meta.friends, {userId, friendId});
    if (!erased.ok()) {
        return indexError(erased.status());
    }
    if (!erased.value()) {
        return Status(StatusCode::Corruption, indexPath_ + ": friendship " +
                                                  pairText(userId, friendId) +
                                                  " is missing from the friendships index");
    }
    meta.recordDigest -= friendDigestTerm(userId, friendId);
    return Status::okStatus();
}

Status DurableStore::writeMetaCounts(PendingOp& op) {
    Result<PageSpan> meta = op.touch(0);
    if (!meta.ok()) {
        return meta.status();
    }
    putU64(meta.value(), kMetaUserCountOffset, userCount_);
    putU64(meta.value(), kMetaFriendCountOffset, friendRecordCount_);
    return Status::okStatus();
}

// Data page 0 is in every mutation's record, so after the record is applied
// its LSN equals the bound LSN written here; open compares the two to tell
// an index of these records from one left beside other records.
Status DurableStore::writeIndexMeta(PendingOp& op) {
    Result<PageSpan> page = op.touch(indexPageId(0));
    if (!page.ok()) {
        return page.status();
    }
    IndexMeta& meta = op.meta();
    meta.boundDataLsn = log_->nextLsn();
    meta.userCount = userCount_;
    meta.friendCount = friendRecordCount_;
    encodeIndexMeta(page.value(), meta);
    return Status::okStatus();
}

std::optional<std::size_t> DurableStore::tailFriendPage() const {
    for (std::size_t i = friendPages_.size(); i > 0; --i) {
        if (friendPages_[i - 1].slots > 0) {
            return i - 1;
        }
    }
    return std::nullopt;
}

// Log first, apply after: every scratch page is stamped with the record's LSN
// and sealed, the record is appended and synced, and only then are the pinned
// frames changed and marked dirty, so no page of the pool changes before its
// record is durable.
Status DurableStore::commit(PendingOp& op) {
    const Lsn lsn = log_->nextLsn();
    std::vector<PageImage> images;
    for (PendingOp::Touched& page : op.pages()) {
        setPageLsn(page.image.bytes, lsn);
        sealChecksum(page.image.bytes);
        images.push_back(page.image);
    }
    // Ascending page ids, so replay extends each file one page at a time;
    // flagged index ids sort after every data id.
    std::ranges::sort(images, {}, &PageImage::id);
    Result<Lsn> appended = log_->append(images);
    if (!appended.ok()) {
        return appended.status();
    }
    Status status = crashAt(CrashPoint::OpAfterWalWrite);
    if (status.ok()) {
        status = log_->flushTo(lsn);
    }
    if (status.ok()) {
        status = crashAt(CrashPoint::OpAfterWalSync);
    }
    if (!status.ok()) {
        return status;
    }
    for (PendingOp::Touched& page : op.pages()) {
        std::ranges::copy(page.image.bytes, page.guard.data().begin());
        page.guard.markDirty();
    }
    return Status::okStatus();
}

Status DurableStore::checkpoint() {
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    const Status checkpointed = runCheckpoint();
    return checkpointed.ok() ? checkpointed : poison(checkpointed);
}

// The old log stays valid until the rename, and it is fully redundant once
// the data file and the index file are synced, so a crash at any step still
// recovers.
Status DurableStore::runCheckpoint() {
    Status status = pool_->flushAll();
    if (status.ok() && indexPool_) {
        status = indexPool_->flushAll();
    }
    if (status.ok()) {
        status = crashAt(CrashPoint::CheckpointAfterFlush);
    }
    if (status.ok()) {
        status = disk_->sync();
    }
    if (status.ok() && indexDisk_) {
        status = indexDisk_->sync();
    }
    if (status.ok()) {
        status = crashAt(CrashPoint::CheckpointAfterDataSync);
    }
    if (!status.ok()) {
        return status;
    }
    return resetLog();
}

// A fresh log is written beside the old one and renamed over it: a log reset
// in place by ftruncate and a header rewrite could leave a torn header that
// cannot be told from corruption.
Status DurableStore::resetLog() {
    const std::string tempPath = walPath_ + ".tmp";
    Status status = WriteAheadLog::writeFresh(tempPath, log_->nextLsn());
    if (status.ok()) {
        status = crashAt(CrashPoint::CheckpointAfterWalTempSync);
    }
    if (status.ok()) {
        status = replaceFileAtomically(tempPath, walPath_);
    }
    if (status.ok()) {
        status = crashAt(CrashPoint::CheckpointAfterWalRename);
    }
    if (!status.ok()) {
        return status;
    }
    Result<WriteAheadLog> reopened = WriteAheadLog::open(walPath_);
    if (!reopened.ok()) {
        return reopened.status();
    }
    *log_ = std::move(reopened).value();
    if (pool_) {
        pool_->attachLog(*log_);
    }
    if (indexPool_) {
        indexPool_->attachLog(*log_);
    }
    return Status::okStatus();
}

Status DurableStore::replaceAll(const std::vector<UserRow>& rows) {
    Status status = refuseWrite();
    if (status.ok()) {
        status = validateRows(rows);
    }
    if (!status.ok()) {
        return status;
    }
    status = runCheckpoint();
    if (status.ok()) {
        status = crashAt(CrashPoint::ReplaceAfterCheckpoint);
    }
    if (!status.ok()) {
        return poison(status);
    }
    // The checkpoint left both pools clean and the log empty, so the snapshot
    // needs none of them; the data file is reopened on whichever file the
    // rename left, and the index, which the snapshot removed, is rebuilt from
    // the new records. After a failed save the index is left as the crash left
    // it, so the files stay exactly as a kill -9 at that step would.
    releaseFiles();
    const Status written =
        writeSnapshotAtomically(path_, rows, options_.cacheBytes, [this](SnapshotStep step) {
            return crashAt(snapshotCrashPoint(step));
        });
    const Status reopened = reopenData(written.ok());
    if (!written.ok()) {
        return poison(written);
    }
    return reopened.ok() ? reopened : poison(reopened);
}

Status DurableStore::reopenData(bool withIndex) {
    Result<DiskManager> disk = DiskManager::openForRecovery(path_);
    if (!disk.ok()) {
        return disk.status();
    }
    disk_.emplace(std::move(disk).value());
    if (withIndex) {
        const Status index = openIndexFile();
        if (!index.ok()) {
            return index;
        }
    }
    return openPoolAndIndex(withIndex).status();
}

void DurableStore::releaseFiles() {
    pool_.reset();
    indexPool_.reset();
    disk_.reset();
    indexDisk_.reset();
}

Status DurableStore::close() {
    if (closed_) {
        return Status(StatusCode::InvalidArgument, path_ + ": the store is closed");
    }
    const Status checkpointed = checkpoint();
    releaseFiles();
    log_.reset();
    lock_.reset();
    closed_ = true;
    return checkpointed;
}

Result<std::vector<UserRow>> DurableStore::readAll() {
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    Result<StoreContents> contents = readStoreContents(*pool_, disk_->pageCount(), path_);
    if (!contents.ok()) {
        return contents.status();
    }
    return std::move(contents.value().rows);
}

Result<std::optional<UserRow>> DurableStore::findUser(std::uint64_t id, LookupPath path) {
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    return path == LookupPath::Index ? findUserByIndex(id) : findUserByScan(id);
}

Result<std::vector<std::uint64_t>> DurableStore::friendsOf(std::uint64_t id, LookupPath path) {
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    return path == LookupPath::Index ? friendsOfByIndex(id) : friendsOfByScan(id);
}

Result<bool> DurableStore::isFriend(std::uint64_t userId, std::uint64_t friendId,
                                    LookupPath path) {
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    return path == LookupPath::Index ? isFriendByIndex(userId, friendId)
                                     : isFriendByScan(userId, friendId);
}

Result<std::optional<UserRow>> DurableStore::findUserByIndex(std::uint64_t id) {
    PoolNodeReader reader(*indexPool_);
    Result<std::optional<IndexValue>> found =
        BTree(TreeKind::Users, options_.indexMaxHeight).find(reader, indexMeta_.users, {id, 0});
    if (!found.ok()) {
        return indexError(found.status());
    }
    if (!found.value()) {
        return std::optional<UserRow>{};
    }
    const RecordLocation at = decodeLocation(*found.value());
    const std::string points = indexPath_ + ": user " + std::to_string(id) + " points at page " +
                               std::to_string(at.page) + " slot " + std::to_string(at.slot);
    if (at.page == 0 || at.page >= disk_->pageCount()) {
        return Status(StatusCode::Corruption, points + ", past the user pages of " + path_);
    }
    Result<PageGuard> page = pool_->fetchPage(at.page);
    if (!page.ok()) {
        return page.status();
    }
    if (pageType(page.value().constData()) != PageType::UserRecords) {
        return Status(StatusCode::Corruption, points + ", which is not a user records page");
    }
    const SlottedPage view(page.value().data());
    Result<std::span<const std::byte>> record = view.read(at.slot);
    if (!record.ok()) {
        return recordReadError(path_, at.page, record.status());
    }
    Result<UserRow> row = decodeUserRecord(record.value(), path_, at.page, at.slot);
    if (!row.ok()) {
        return row.status();
    }
    if (row.value().id != id) {
        return Status(StatusCode::Corruption,
                      points + ", which holds user " + std::to_string(row.value().id));
    }
    return std::optional<UserRow>(std::move(row).value());
}

// The friends of one user are one key range of the friendships tree, in
// ascending friend id order.
Result<std::vector<std::uint64_t>> DurableStore::friendsOfByIndex(std::uint64_t id) {
    std::vector<std::uint64_t> friends;
    PoolNodeReader reader(*indexPool_);
    const Status scanned = BTree(TreeKind::Friends, options_.indexMaxHeight)
                               .scanFrom(reader, indexMeta_.friends, {id, 0},
                                         [&](IndexKey key, std::span<const std::byte>) {
                                             if (key.hi != id) {
                                                 return false;
                                             }
                                             friends.push_back(key.lo);
                                             return true;
                                         });
    if (!scanned.ok()) {
        return indexError(scanned);
    }
    return friends;
}

Result<bool> DurableStore::isFriendByIndex(std::uint64_t userId, std::uint64_t friendId) {
    PoolNodeReader reader(*indexPool_);
    Result<std::optional<IndexValue>> found =
        BTree(TreeKind::Friends, options_.indexMaxHeight)
            .find(reader, indexMeta_.friends, {userId, friendId});
    if (!found.ok()) {
        return indexError(found.status());
    }
    return found.value().has_value();
}

Result<std::optional<UserRow>> DurableStore::findUserByScan(std::uint64_t id) {
    for (PageId pageId : userPages_) {
        Result<PageGuard> page = pool_->fetchPage(pageId);
        if (!page.ok()) {
            return page.status();
        }
        const SlottedPage view(page.value().data());
        for (std::uint16_t slot = 0; slot < view.slotCount(); ++slot) {
            Result<std::span<const std::byte>> record = view.read(slot);
            if (!record.ok()) {
                return recordReadError(path_, pageId, record.status());
            }
            if (userRecordShapeOk(record.value()) && getU64(record.value(), 0) != id) {
                continue;
            }
            Result<UserRow> row = decodeUserRecord(record.value(), path_, pageId, slot);
            if (!row.ok()) {
                return row.status();
            }
            return std::optional<UserRow>(std::move(row).value());
        }
    }
    return std::optional<UserRow>{};
}

Status DurableStore::scanFriendRecords(
    const std::function<bool(std::uint64_t, std::uint64_t)>& visit) {
    for (const FriendPage& friendPage : friendPages_) {
        Result<PageGuard> page = pool_->fetchPage(friendPage.id);
        if (!page.ok()) {
            return page.status();
        }
        const SlottedPage view(page.value().data());
        for (std::uint16_t slot = 0; slot < view.slotCount(); ++slot) {
            Result<std::span<const std::byte>> record = view.read(slot);
            if (!record.ok()) {
                return recordReadError(path_, friendPage.id, record.status());
            }
            if (record.value().size() != kFriendRecordBytes) {
                return Status(StatusCode::Corruption,
                              path_ + ": page " + std::to_string(friendPage.id) +
                                  ": malformed friendship record in slot " + std::to_string(slot));
            }
            if (!visit(getU64(record.value(), 0), getU64(record.value(), 8))) {
                return Status::okStatus();
            }
        }
    }
    return Status::okStatus();
}

Result<std::vector<std::uint64_t>> DurableStore::friendsOfByScan(std::uint64_t id) {
    std::vector<std::uint64_t> friends;
    const Status scanned = scanFriendRecords([&](std::uint64_t userId, std::uint64_t friendId) {
        if (userId == id) {
            friends.push_back(friendId);
        }
        return true;
    });
    if (!scanned.ok()) {
        return scanned;
    }
    std::ranges::sort(friends);
    return friends;
}

Result<bool> DurableStore::isFriendByScan(std::uint64_t userId, std::uint64_t friendId) {
    bool found = false;
    const Status scanned = scanFriendRecords([&](std::uint64_t user, std::uint64_t other) {
        found = user == userId && other == friendId;
        return !found;
    });
    if (!scanned.ok()) {
        return scanned;
    }
    return found;
}

Status DurableStore::verifyIndex() {
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    Result<StoreContents> contents = readStoreContents(*pool_, disk_->pageCount(), path_);
    if (!contents.ok()) {
        return contents.status();
    }
    return verifyIndexAgainst(contents.value());
}

// Keys are compared before the tree structure, so a key missing from a leaf
// is named even though it also breaks the tree's entry total.
Status DurableStore::verifyIndexAgainst(const StoreContents& contents) {
    PoolNodeReader reader(*indexPool_);
    Status status = verifyUsersIndex(reader, contents);
    if (status.ok()) {
        status = verifyFriendsIndex(reader, contents);
    }
    if (!status.ok()) {
        return status;
    }
    status = BTree(TreeKind::Users, options_.indexMaxHeight).verify(reader, indexMeta_.users);
    if (status.ok()) {
        status =
            BTree(TreeKind::Friends, options_.indexMaxHeight).verify(reader, indexMeta_.friends);
    }
    if (!status.ok()) {
        return indexError(status);
    }
    return verifyIndexMeta(contents);
}

Status DurableStore::indexDiffers(const std::string& what) const {
    return Status(StatusCode::Corruption, indexPath_ + ": " + what);
}

Status DurableStore::verifyUsersIndex(NodeAccess& reader, const StoreContents& contents) {
    std::string difference;
    std::size_t next = 0;
    auto missing = [&](std::size_t i) {
        return "user " + std::to_string(contents.rows[i].id) + " is missing from the users index";
    };
    const Status status = BTree(TreeKind::Users, options_.indexMaxHeight).scanFrom(
        reader, indexMeta_.users, {0, 0}, [&](IndexKey key, std::span<const std::byte> value) {
            const RecordLocation at = decodeLocation(value);
            if (next >= contents.rows.size() || key.hi < contents.rows[next].id) {
                difference = "the users index holds user " + std::to_string(key.hi) +
                             ", which no record holds";
            } else if (key.hi > contents.rows[next].id) {
                difference = missing(next);
            } else if (at != contents.userLocations[next]) {
                const RecordLocation real = contents.userLocations[next];
                difference = "user " + std::to_string(key.hi) + " points at page " +
                             std::to_string(at.page) + " slot " + std::to_string(at.slot) +
                             ", but its record is at page " + std::to_string(real.page) +
                             " slot " + std::to_string(real.slot);
            }
            ++next;
            return difference.empty();
        });
    if (!status.ok()) {
        return indexError(status);
    }
    if (difference.empty() && next < contents.rows.size()) {
        difference = missing(next);
    }
    return difference.empty() ? Status::okStatus() : indexDiffers(difference);
}

Status DurableStore::verifyFriendsIndex(NodeAccess& reader, const StoreContents& contents) {
    std::vector<IndexKey> expected;
    expected.reserve(contents.friendLocations.size());
    for (const FriendRecordLocation& location : contents.friendLocations) {
        expected.push_back({location.userId, location.friendId});
    }
    std::ranges::sort(expected);
    auto missing = [&](std::size_t i) {
        return "friendship " + pairText(expected[i].hi, expected[i].lo) +
               " is missing from the friendships index";
    };
    std::string difference;
    std::size_t next = 0;
    const Status status = BTree(TreeKind::Friends, options_.indexMaxHeight).scanFrom(
        reader, indexMeta_.friends, {0, 0}, [&](IndexKey key, std::span<const std::byte>) {
            if (next >= expected.size() || key < expected[next]) {
                difference = "the friendships index holds friendship " +
                             pairText(key.hi, key.lo) + ", which no record holds";
            } else if (expected[next] < key) {
                difference = missing(next);
            }
            ++next;
            return difference.empty();
        });
    if (!status.ok()) {
        return indexError(status);
    }
    if (difference.empty() && next < expected.size()) {
        difference = missing(next);
    }
    return difference.empty() ? Status::okStatus() : indexDiffers(difference);
}

// The meta page on file is what the next open trusts, so it must hold what
// the last mutation committed and match the records.
Status DurableStore::verifyIndexMeta(const StoreContents& contents) {
    Result<PageGuard> metaPage = indexPool_->fetchPage(indexPageId(0));
    if (!metaPage.ok()) {
        return metaPage.status();
    }
    Result<IndexMeta> stored = decodeIndexMeta(metaPage.value().constData(), indexPath_);
    if (!stored.ok()) {
        return stored.status();
    }
    if (stored.value() != indexMeta_) {
        return indexDiffers("the meta page differs from the last committed mutation");
    }
    if (indexMeta_.userCount != contents.rows.size() ||
        indexMeta_.friendCount != contents.friendLocations.size()) {
        return indexDiffers("the meta page records " + std::to_string(indexMeta_.userCount) +
                            " users and " + std::to_string(indexMeta_.friendCount) +
                            " friendship records but the store holds " +
                            std::to_string(contents.rows.size()) + " and " +
                            std::to_string(contents.friendLocations.size()));
    }
    Result<Lsn> dataLsn = dataMetaLsn();
    if (!dataLsn.ok()) {
        return dataLsn.status();
    }
    if (indexMeta_.boundDataLsn != dataLsn.value()) {
        return indexDiffers("the meta page is bound to LSN " +
                            std::to_string(indexMeta_.boundDataLsn) +
                            " but data page 0 carries LSN " + std::to_string(dataLsn.value()));
    }
    const std::uint64_t digest = recordDigest(contents);
    if (indexMeta_.recordDigest != digest) {
        return indexDiffers("the meta page records digest " +
                            std::to_string(indexMeta_.recordDigest) + " but the records give " +
                            std::to_string(digest));
    }
    return Status::okStatus();
}

DurableStore::PoolStats DurableStore::poolStats() const {
    PoolStats stats;
    if (pool_) {
        stats.data = pool_->stats();
    }
    if (indexPool_) {
        stats.index = indexPool_->stats();
    }
    return stats;
}

std::uint64_t DurableStore::indexPageCount() const {
    return indexDisk_ ? indexDisk_->pageCount() : 0;
}

std::uint64_t DurableStore::userCount() const {
    return userCount_;
}

std::uint64_t DurableStore::friendRecordCount() const {
    return friendRecordCount_;
}

std::uint64_t DurableStore::logRecordCount() const {
    return log_ ? log_->recordCount() : 0;
}

const RecoveryReport& DurableStore::lastRecovery() const {
    return lastRecovery_;
}

const std::string& DurableStore::path() const {
    return path_;
}

Status DurableStore::crashAt(CrashPoint point) const {
    if (point != CrashPoint::None && options_.crashPoint == point) {
        return Status(StatusCode::IoError,
                      path_ + ": simulated crash at " + std::string(crashPointName(point)));
    }
    return Status::okStatus();
}

Status DurableStore::poison(Status cause) {
    if (!firstError_) {
        firstError_ = cause.message();
    }
    return cause;
}

}  // namespace graphstore::storage
