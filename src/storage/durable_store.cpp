#include "storage/durable_store.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <mutex>
#include <shared_mutex>
#include <unordered_set>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

#include "storage/index_verify.h"
#include "storage/slotted_page.h"

// Open, recovery, the log-first mutation protocol, checkpoints and the
// whole-store replace of the durable store; the contract is in
// durable_store.h.

namespace graphstore::storage {

namespace {

FriendRecordLocation decodeFriendRecord(std::span<const std::byte> record, RecordLocation at) {
    return {getU64(record, 0), getU64(record, 8), at};
}

// Opens that find <path>.lock replaced between their open and their flock
// before one gives up; each retry needs another process to replace the file.
constexpr int kLockAttempts = 100;

// post: an open descriptor for lockPath and created set when this call made
//       the file; O_EXCL makes created exact even when another open creates
//       the file at the same moment. betweenOpens, when set, runs after each
//       O_EXCL attempt that found the file and before the reopen
Result<UniqueFd> openLockFile(const std::string& lockPath, bool& created,
                              const std::function<void()>& betweenOpens) {
    // Another open can unlink an unused lock file between the O_EXCL attempt
    // and the reopen, so a reopen that finds no file starts over; a few
    // attempts bound the loop against a path that keeps changing.
    constexpr int kLockFileOpenAttempts = 3;
    for (int attempt = 1;; ++attempt) {
        Result<UniqueFd> made = openRegularFile(lockPath, O_CREAT | O_EXCL | O_RDWR);
        created = made.ok();
        if (created) {
            return made;
        }
        if (betweenOpens) {
            betweenOpens();
        }
        Result<UniqueFd> reopened = openRegularFile(lockPath, O_RDWR);
        struct stat info {};
        if (reopened.ok() || attempt == kLockFileOpenAttempts ||
            ::lstat(lockPath.c_str(), &info) == 0 || errno != ENOENT) {
            return reopened;
        }
    }
}

// post: true when fd and the entry named path are the same file (st_dev and
//       st_ino), false when path names another file or nothing; IoError
//       naming path when either status cannot be read
Result<bool> isFileAtPath(int fd, const std::string& path) {
    struct stat held {};
    if (::fstat(fd, &held) != 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot read file status: " + errnoText(err));
    }
    struct stat named {};
    if (::lstat(path.c_str(), &named) != 0) {
        const int err = errno;
        if (err == ENOENT) {
            return false;
        }
        return Status(StatusCode::IoError, path + ": cannot read file status: " + errnoText(err));
    }
    return held.st_dev == named.st_dev && held.st_ino == named.st_ino;
}

bool isIndexPageType(PageType type) {
    return type == PageType::IndexMeta || type == PageType::IndexInternal ||
           type == PageType::IndexLeaf;
}

CrashPoint snapshotCrashPoint(SnapshotStep step) {
    switch (step) {
        case SnapshotStep::TempSynced: return CrashPoint::ReplaceAfterSnapshotTempSync;
        case SnapshotStep::IndexRemoved: return CrashPoint::ReplaceAfterIndexRemove;
        case SnapshotStep::Renamed: return CrashPoint::ReplaceAfterSnapshotRename;
    }
    return CrashPoint::None;
}

// post: InvalidArgument naming indexPath when the bulk-built tree of kind
//       over keys entries is taller than maxHeight
Status checkBulkHeight(const std::string& indexPath, std::uint16_t maxHeight, TreeKind kind,
                       std::uint64_t keys) {
    const std::uint16_t height = bulkBuildHeight(kind, keys);
    if (height <= maxHeight) {
        return Status::okStatus();
    }
    return Status(StatusCode::InvalidArgument,
                  indexPath + ": the " + kindName(kind) + " index of " + std::to_string(keys) +
                      " records needs height " + std::to_string(height) +
                      ", above indexMaxHeight " + std::to_string(maxHeight));
}

// post: InvalidArgument naming indexPath when a kind tree of height is
//       taller than maxHeight
Status checkTreeHeight(const std::string& indexPath, std::uint16_t maxHeight, TreeKind kind,
                       std::uint16_t height) {
    if (height <= maxHeight) {
        return Status::okStatus();
    }
    return Status(StatusCode::InvalidArgument,
                  indexPath + ": the " + kindName(kind) + " index has height " +
                      std::to_string(height) + ", above indexMaxHeight " +
                      std::to_string(maxHeight));
}

}  // namespace

std::string friendshipRefusal(BatchOp::Kind kind, std::uint64_t a, std::uint64_t b,
                              bool abStored, bool baStored) {
    const std::string pair = std::to_string(a) + "-" + std::to_string(b);
    if (kind == BatchOp::Kind::AddFriendship && abStored && baStored) {
        return "friendship " + pair + " already exists";
    }
    if (kind == BatchOp::Kind::RemoveFriendship && !abStored && !baStored) {
        return "friendship " + pair + " does not exist";
    }
    return {};
}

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
        case CrashPoint::TxnAfterFirstRecordSync: return "TxnAfterFirstRecordSync";
        case CrashPoint::TxnAfterLastRecordWrite: return "TxnAfterLastRecordWrite";
        case CrashPoint::TxnAfterCommitSync: return "TxnAfterCommitSync";
        case CrashPoint::ReplAfterLogSync: return "ReplAfterLogSync";
        case CrashPoint::ReplAfterReplay: return "ReplAfterReplay";
        case CrashPoint::SnapshotAfterWalUnlink: return "SnapshotAfterWalUnlink";
        case CrashPoint::SnapshotAfterRename: return "SnapshotAfterRename";
        case CrashPoint::ReplAfterFirstRecordSync: return "ReplAfterFirstRecordSync";
    }
    return "Unknown";
}

namespace {

// The caps and the new-page mode of one PendingOp.
struct PendingLimits {
    std::size_t dataPages = kMaxDataImages;
    std::size_t indexPages = kMaxIndexImages;
    // Names the change in the cap message: "mutation" or "transaction".
    const char* what = "mutation";
    // With both disks set, new pages are deferred, as PendingOp describes.
    DiskManager* dataDisk = nullptr;
    DiskManager* indexDisk = nullptr;
};

}  // namespace

// The pages one mutation touches: each is pinned in its pool (data pages in
// the data pool, index pages in the index pool) and changed only in a scratch
// copy, so a failed append or sync leaves both pools untouched. Data and index
// pages are counted against their own caps, reserved up front so the scratch
// spans handed out stay valid for the whole mutation. As the NodeAccess of
// the B+ tree it lets a tree change see its own earlier node changes, and it
// carries the index meta the mutation builds.
//
// A transaction's op defers its new pages: touchNew hands out a scratch page
// with the id the file's next allocation will give, and materialize takes the
// pool frames once every change is built, before the first log record is
// written. A transaction refused before it writes then leaves both files and
// both pools as they were, so the store needs no poison and no reopen, and
// nothing that can fail runs after the closing record is synced.
class DurableStore::PendingOp : public NodeAccess {
public:
    struct Touched {
        std::optional<PageGuard> guard;
        PageImage image;
        // Set for a deferred new page, which has no frame until materialize.
        std::optional<PageType> deferredType;
    };

    using Limits = PendingLimits;

    PendingOp(BufferPool& data, BufferPool& index, const IndexMeta& meta, Limits limits = {})
        : data_(data), index_(index), meta_(meta), limits_(limits) {
        pages_.reserve(limits_.dataPages + limits_.indexPages);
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
        if (limits_.dataDisk != nullptr && limits_.indexDisk != nullptr) {
            DiskManager& disk = indexPage ? *limits_.indexDisk : *limits_.dataDisk;
            std::size_t& deferred = indexPage ? deferredIndex_ : deferredData_;
            const PageId id = disk.firstId() + disk.pageCount() + deferred;
            ++deferred;
            ++(indexPage ? indexPages_ : dataPages_);
            Touched& page = pages_.emplace_back();
            page.image.id = id;
            page.deferredType = type;
            initPage(page.image.bytes, id, type);
            return PageSpan(page.image.bytes);
        }
        Result<PageGuard> created = poolFor(indexPage).newPage(type);
        if (!created.ok()) {
            return created.status();
        }
        return keep(std::move(created).value(), indexPage);
    }

    // pre: every change of the op is built and none of its records is written
    // post: every deferred page has its pool frame, taken in creation order so
    //       each gets the id touchNew predicted; Corruption when one does not
    Status materialize() {
        for (Touched& page : pages_) {
            if (!page.deferredType) {
                continue;
            }
            const bool indexPage = isIndexPageId(page.image.id);
            Result<PageGuard> created = poolFor(indexPage).newPage(*page.deferredType);
            if (!created.ok()) {
                return created.status();
            }
            if (created.value().pageId() != page.image.id) {
                return Status(StatusCode::Corruption,
                              "a transaction's new page " + std::to_string(page.image.id) +
                                  " was allocated as page " +
                                  std::to_string(created.value().pageId()));
            }
            page.guard.emplace(std::move(created).value());
            page.deferredType.reset();
        }
        return Status::okStatus();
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

    // post: the touched pages in ascending page id order, so replay extends
    //       each file one page at a time; flagged index ids sort after every
    //       data id
    std::vector<Touched*> sortedPages() {
        std::vector<Touched*> sorted;
        sorted.reserve(pages_.size());
        for (Touched& page : pages_) {
            sorted.push_back(&page);
        }
        std::ranges::sort(sorted, {}, [](const Touched* page) { return page->image.id; });
        return sorted;
    }

    // post: each scratch page stamped with lsn and sealed; their images, in
    //       the order given
    static std::vector<PageImage> sealImages(std::span<Touched* const> pages, Lsn lsn) {
        std::vector<PageImage> images;
        images.reserve(pages.size());
        for (Touched* page : pages) {
            setPageLsn(page->image.bytes, lsn);
            sealChecksum(page->image.bytes);
            images.push_back(page->image);
        }
        return images;
    }

    // pre: the records holding every image are durable
    // post: each scratch image copied into its pinned frame, marked dirty
    void installImages() {
        for (Touched& page : pages_) {
            std::ranges::copy(page.image.bytes, page.guard->data().begin());
            page.guard->markDirty();
        }
    }

    IndexMeta& meta() { return meta_; }
    std::size_t dataPages() const { return dataPages_; }
    std::size_t indexPages() const { return indexPages_; }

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
        const std::size_t cap = indexPage ? limits_.indexPages : limits_.dataPages;
        if (used == cap) {
            return Status(StatusCode::InvalidArgument,
                          std::string("a ") + limits_.what + " touches more than " +
                              std::to_string(cap) + (indexPage ? " index pages" : " data pages"));
        }
        return Status::okStatus();
    }

    PageSpan keep(PageGuard guard, bool indexPage) {
        ++(indexPage ? indexPages_ : dataPages_);
        Touched& page = pages_.emplace_back();
        page.image.id = guard.pageId();
        std::ranges::copy(guard.constData(), page.image.bytes.begin());
        page.guard.emplace(std::move(guard));
        return PageSpan(page.image.bytes);
    }

    BufferPool& data_;
    BufferPool& index_;
    IndexMeta meta_;
    Limits limits_;
    std::vector<Touched> pages_;
    std::size_t dataPages_ = 0;
    std::size_t indexPages_ = 0;
    std::size_t deferredData_ = 0;
    std::size_t deferredIndex_ = 0;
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

Status DurableStore::checkOptions(const std::string& path, const DurableOptions& options) {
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
    return Status::okStatus();
}

Result<std::unique_ptr<DurableStore>> DurableStore::open(const std::string& path,
                                                         DurableOptions options) {
    const Status checked = checkOptions(path, options);
    if (!checked.ok()) {
        return checked;
    }
    auto store = std::make_unique<DurableStore>(OpenKey{}, path, options);
    const Status opened = store->openFiles(nullptr);
    if (!opened.ok()) {
        return opened;
    }
    return store;
}

Result<DurableStore::OpenedStore> DurableStore::openWithRows(const std::string& path,
                                                             DurableOptions options) {
    const Status checked = checkOptions(path, options);
    if (!checked.ok()) {
        return checked;
    }
    OpenedStore opened{std::make_unique<DurableStore>(OpenKey{}, path, options), {}};
    const Status status = opened.store->openFiles(&opened.rows);
    if (!status.ok()) {
        return status;
    }
    return opened;
}

Status DurableStore::openFiles(std::vector<UserRow>* rowsOut) {
    // flock ties the lock to the open file description, and process exit
    // closes every descriptor, so a kill -9 never leaves a stale lock. The
    // lock file is never renamed, unlike the data file and the log.
    const std::string lockPath = path_ + ".lock";
    if (!options_.createIfMissing) {
        // Checked before the lock file is created, so the common miss leaves
        // no file at all; the check under the flock in prepareFiles is the
        // one that decides, because the store can vanish between the two.
        const Status present = refuseMissingStore();
        if (!present.ok()) {
            return present;
        }
    }
    bool lockCreated = false;
    Status status = lockStore(lockPath, lockCreated);
    if (status.ok()) {
        status = prepareFiles(lockCreated);
    }
    if (status.ok()) {
        status = openLogAndRecover();
    }
    if (!status.ok()) {
        return status;
    }
    Result<bool> opened = openPoolAndIndex(true, rowsOut);
    if (!opened.ok()) {
        return opened.status();
    }
    lastRecovery_.indexRebuilt = opened.value() ? 1 : 0;
    return Status::okStatus();
}

// A flock guards the file it was taken on, not the path. The lock file can be
// unlinked while this open waits between its open and its flock (prepareFiles
// and graphstore load remove an unused one), and a later open then locks a
// different file at the path. So a flock counts only once the path still names the
// locked file; otherwise the open starts over.
Status DurableStore::lockStore(const std::string& lockPath, bool& lockCreated) {
    for (int attempt = 0; lock_.get() < 0; ++attempt) {
        if (attempt == kLockAttempts) {
            return Status(StatusCode::IoError,
                          lockPath + ": the lock file was replaced during every one of " +
                              std::to_string(kLockAttempts) + " attempts to lock it");
        }
        Result<UniqueFd> lock =
            openLockFile(lockPath, lockCreated, options_.betweenLockFileOpens);
        if (!lock.ok()) {
            return lock.status();
        }
        if (options_.afterLockFileOpen) {
            options_.afterLockFileOpen();
        }
        if (::flock(lock.value().get(), LOCK_EX | LOCK_NB) != 0) {
            const int err = errno;
            if (err == EWOULDBLOCK) {
                return Status(StatusCode::IoError,
                              path_ + ": the store is open in another handle or process");
            }
            return Status(StatusCode::IoError, lockPath + ": cannot lock: " + errnoText(err));
        }
        const Result<bool> current = isFileAtPath(lock.value().get(), lockPath);
        if (!current.ok()) {
            return current.status();
        }
        if (current.value()) {
            lock_ = std::move(lock).value();
        }
    }
    return Status::okStatus();
}

Status DurableStore::openLogAndRecover() {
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
    Status status = openIndexFile();
    if (status.ok()) {
        status = recoverIfNeeded();
    }
    // A version 1 log cannot hold a record group, so a store opened on one
    // gets a fresh log in the current format before its first write.
    if (status.ok() && log_->formatVersion() != kWalFormatVersion) {
        status = resetLog();
    }
    return status;
}

// A missing index file is not an error: redo then skips index images and the
// index is rebuilt from the records after replay.
Status DurableStore::openIndexFile() {
    const Status regular = refuseNonRegularPath(indexPath_);
    if (!regular.ok()) {
        return regular;
    }
    const Result<bool> exists = pathExists(indexPath_);
    if (!exists.ok() || !exists.value()) {
        return exists.status();
    }
    Result<DiskManager> index = DiskManager::openForRecovery(indexPath_, kIndexPageFlag);
    if (!index.ok()) {
        return index.status();
    }
    indexDisk_.emplace(std::move(index).value());
    return Status::okStatus();
}

// A data file that is gone while its log holds records is Corruption with or
// without createIfMissing, so the confirmed changes in the log are reported
// lost rather than hidden behind a NotFound.
Status DurableStore::refuseMissingStore() const {
    const Result<bool> dataExists = pathExists(path_);
    if (!dataExists.ok() || dataExists.value()) {
        return dataExists.status();
    }
    const Result<bool> logged = logFileHasRecords(walPath_);
    if (!logged.ok()) {
        return logged.status();
    }
    if (logged.value()) {
        return Status(StatusCode::Corruption,
                      path_ + ": the data file is missing but " + walPath_ + " holds log records");
    }
    return Status(StatusCode::NotFound, path_ + ": no store at this path");
}

// Only a lock file this open created is removed: one that was there before
// may guard another process's store. It is unlinked while the flock is held
// and only while the path still names the locked file, so an open that has
// the same file open finds the path changed after its flock and starts over
// on a new lock file.
Status DurableStore::dropCreatedLock() {
    const std::string lockPath = path_ + ".lock";
    const Result<bool> current = isFileAtPath(lock_.get(), lockPath);
    Status removed = current.status();
    if (current.ok() && current.value()) {
        removed = removeFileIfExists(lockPath);
    }
    lock_.reset();
    return removed;
}

Status DurableStore::prepareFiles(bool lockCreated) {
    const Status regular = refuseNonRegularPath(path_);
    if (!regular.ok()) {
        return regular;
    }
    const Status missing = refuseMissingStore();
    if (missing.code() == StatusCode::NotFound) {
        if (!options_.createIfMissing) {
            // The open reports the store as this check found it; a store
            // that appears later is seen by the next open.
            const Status dropped = lockCreated ? dropCreatedLock() : Status::okStatus();
            return dropped.ok() ? missing : dropped;
        }
        const Status created = writeSnapshotAtomically(path_, {}, options_.cacheBytes);
        if (!created.ok()) {
            return created;
        }
        return WriteAheadLog::createAtomically(walPath_, 1);
    }
    if (!missing.ok()) {
        return missing;
    }
    const Result<bool> walExists = pathExists(walPath_);
    if (!walExists.ok() || walExists.value()) {
        return walExists.status();
    }
    // saveUsers removes <path>.idx, so an index here outlived a lost log: its
    // pages may carry LSNs above every data page, which the new log would
    // issue again, or describe changes the data file never got. It is
    // removed and rebuilt from the records at open; a non-regular path is
    // left for openIndexFile to refuse.
    Status status = refuseNonRegularPath(indexPath_);
    if (status.ok()) {
        const Result<bool> indexExists = pathExists(indexPath_);
        status = indexExists.status();
        if (status.ok() && indexExists.value()) {
            status = removeFileIfExists(indexPath_);
            if (status.ok()) {
                status = syncParentDirectory(indexPath_);
            }
        }
    }
    if (!status.ok()) {
        return status;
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
    if (log_->recordCount() == 0 && log_->tornBytesCut() == 0 && log_->groupRecordsCut() == 0) {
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

Result<bool> DurableStore::openPoolAndIndex(bool withIndex, std::vector<UserRow>* rowsOut) {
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
    Result<bool> rebuilt = loadOrRebuildIndex(contents.value());
    // The records are authoritative and the index is derived: the digest
    // check inside loadOrRebuildIndex reads the rows to decide a rebuild, so
    // they are handed out only after it has used them.
    if (rebuilt.ok() && rowsOut != nullptr) {
        *rowsOut = std::move(contents.value().rows);
    }
    return rebuilt;
}

// The records are authoritative and the index is derived, so an index that
// is absent or bound to other records (an old store, a copied data file, a
// write by a binary that keeps no index) is rebuilt with no data loss. A
// damaged index page or meta is an error: rebuilding over it would hide disk
// damage the data path reports as Corruption.
Result<bool> DurableStore::loadOrRebuildIndex(const StoreContents& contents) {
    Result<Lsn> dataLsn = dataMetaLsn(*pool_);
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
    // Refused before the build, so open never publishes a <path>.idx whose
    // trees it would then refuse.
    Status status = checkTreeHeight(indexPath_, options_.indexMaxHeight, TreeKind::Users,
                                    bulkBuildHeight(TreeKind::Users, contents.rows.size()));
    if (status.ok()) {
        status = checkTreeHeight(
            indexPath_, options_.indexMaxHeight, TreeKind::Friends,
            bulkBuildHeight(TreeKind::Friends, contents.friendLocations.size()));
    }
    if (status.ok()) {
        status = rebuildIndexFile(contents, dataLsn.value());
    }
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

Status DurableStore::checkIndexHeights() const {
    for (const auto& [kind, root] : {std::pair{TreeKind::Users, indexMeta_.users},
                                     std::pair{TreeKind::Friends, indexMeta_.friends}}) {
        const Status checked = checkTreeHeight(indexPath_, options_.indexMaxHeight, kind,
                                               root.height);
        if (!checked.ok()) {
            return checked;
        }
    }
    return Status::okStatus();
}

Status DurableStore::indexError(const Status& cause) const {
    return indexFileError(path_, indexPath_, cause);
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
    // Sized once for every record, so the inserts below never rehash.
    friendIndex_.reserve(contents.friendLocations.size());
    for (const FriendRecordLocation& location : contents.friendLocations) {
        if (location.friendId >= users) {
            return Status(StatusCode::Corruption,
                          path_ + ": friendship " +
                              pairText(location.userId, location.friendId) +
                              " names an unknown user");
        }
        if (!friendIndex_.emplace(FriendKey{location.userId, location.friendId}, location.at)
                 .second) {
            return Status(StatusCode::Corruption,
                          path_ + ": friendship " +
                              pairText(location.userId, location.friendId) + " appears twice");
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
    std::uint64_t friendships = 0;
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
        friendships += row.friends.size();
    }
    const Status users =
        checkBulkHeight(indexPath_, options_.indexMaxHeight, TreeKind::Users, rows.size());
    return users.ok() ? checkBulkHeight(indexPath_, options_.indexMaxHeight, TreeKind::Friends,
                                        friendships)
                      : users;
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
                      indexPath_ + ": the " + kindName(kind) + " index is full");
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
    const std::unique_lock<SharedLatch> lock(latch_);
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
    const std::unique_lock<SharedLatch> lock(latch_);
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
    if (status.ok()) {
        const std::string refusal = friendshipRefusal(BatchOp::Kind::AddFriendship, a, b,
                                                      hasFriendship(a, b), hasFriendship(b, a));
        if (!refusal.empty()) {
            status = Status(StatusCode::InvalidArgument, path_ + ": " + refusal);
        }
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
    return runMutation([&](PendingOp& op) { return addMissingDirections(op, a, b); });
}

Status DurableStore::addMissingDirections(PendingOp& op, std::uint64_t a, std::uint64_t b) {
    for (const auto& [user, other] : {std::pair{a, b}, std::pair{b, a}}) {
        if (!hasFriendship(user, other)) {
            const Status appended = appendFriendRecord(op, user, other);
            if (!appended.ok()) {
                return appended;
            }
        }
    }
    return writeMetaCounts(op);
}

Status DurableStore::removeFriendship(std::uint64_t a, std::uint64_t b) {
    const std::unique_lock<SharedLatch> lock(latch_);
    Status status = refuseWrite();
    if (status.ok()) {
        status = checkUser(a);
    }
    if (status.ok()) {
        status = checkUser(b);
    }
    if (status.ok()) {
        const std::string refusal = friendshipRefusal(BatchOp::Kind::RemoveFriendship, a, b,
                                                      hasFriendship(a, b), hasFriendship(b, a));
        if (!refusal.empty()) {
            status = Status(StatusCode::InvalidArgument, path_ + ": " + refusal);
        }
    }
    if (status.ok()) {
        status = checkpointIfDue();
    }
    if (!status.ok()) {
        return status;
    }
    return runMutation([&](PendingOp& op) { return removePresentDirections(op, a, b); });
}

Status DurableStore::removePresentDirections(PendingOp& op, std::uint64_t a, std::uint64_t b) {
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
    const std::vector<PageImage> images = PendingOp::sealImages(op.sortedPages(), lsn);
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
    op.installImages();
    return Status::okStatus();
}

struct DurableStore::IndexState {
    std::uint64_t userCount = 0;
    std::uint64_t friendRecordCount = 0;
    std::vector<PageId> userPages;
    std::vector<FriendPage> friendPages;
    std::unordered_map<FriendKey, RecordLocation, FriendKeyHash> friendIndex;
    IndexMeta indexMeta;
};

DurableStore::IndexState DurableStore::saveIndexState() const {
    return {userCount_, friendRecordCount_, userPages_, friendPages_, friendIndex_, indexMeta_};
}

void DurableStore::restoreIndexState(IndexState state) {
    userCount_ = state.userCount;
    friendRecordCount_ = state.friendRecordCount;
    userPages_ = std::move(state.userPages);
    friendPages_ = std::move(state.friendPages);
    friendIndex_ = std::move(state.friendIndex);
    indexMeta_ = state.indexMeta;
}

// The checks of addUser, addFriendship and removeFriendship with their
// messages, run over the ops in order against the friendships the earlier
// ops add and remove, before any page is touched.
// The friendships a batch's earlier ops add and remove, seen by its later ops.
struct DurableStore::BatchFriendships {
    std::unordered_set<FriendKey, FriendKeyHash> added;
    std::unordered_set<FriendKey, FriendKeyHash> removed;

    // post: both directions of (a, b) marked added or removed
    void record(std::uint64_t a, std::uint64_t b, bool adding) {
        for (const FriendKey key : {FriendKey{a, b}, FriendKey{b, a}}) {
            (adding ? removed : added).erase(key);
            (adding ? added : removed).insert(key);
        }
    }
};

Status DurableStore::validateBatch(std::span<const BatchOp> ops) const {
    std::uint64_t users = userCount_;
    BatchFriendships seen;
    for (std::size_t i = 0; i < ops.size(); ++i) {
        const BatchOp& change = ops[i];
        const std::string reason = change.kind == BatchOp::Kind::AddUser
                                       ? addUserRefusal(change.row, users)
                                       : friendChangeRefusal(change, users, seen);
        if (!reason.empty()) {
            return Status(StatusCode::InvalidArgument,
                          path_ + ": change " + std::to_string(i) + ": " + reason);
        }
        if (change.kind == BatchOp::Kind::AddUser) {
            ++users;
        } else {
            seen.record(change.a, change.b, change.kind == BatchOp::Kind::AddFriendship);
        }
    }
    return Status::okStatus();
}

std::string DurableStore::addUserRefusal(const UserRow& row, std::uint64_t users) const {
    if (row.id != users) {
        return "user id " + std::to_string(row.id) + " is not the next id " +
               std::to_string(users);
    }
    if (!row.friends.empty()) {
        return "user " + std::to_string(row.id) +
               ": a new user has no friends; add them with addFriendship";
    }
    const Status sizes = checkRecordSizes(path_, {row});
    if (sizes.ok()) {
        return "";
    }
    const std::string prefix = path_ + ": ";
    return sizes.message().starts_with(prefix) ? sizes.message().substr(prefix.size())
                                               : sizes.message();
}

std::string DurableStore::friendChangeRefusal(const BatchOp& change, std::uint64_t users,
                                              const BatchFriendships& seen) const {
    const std::uint64_t a = change.a;
    const std::uint64_t b = change.b;
    if (a >= users || b >= users) {
        return "unknown user " + std::to_string(a >= users ? a : b);
    }
    if (change.kind == BatchOp::Kind::AddFriendship && a == b) {
        return "user " + std::to_string(a) + " cannot befriend itself";
    }
    const auto friends = [&](std::uint64_t u, std::uint64_t v) {
        const FriendKey key{u, v};
        return seen.added.contains(key) || (hasFriendship(u, v) && !seen.removed.contains(key));
    };
    return friendshipRefusal(change.kind, a, b, friends(a, b), friends(b, a));
}

Status DurableStore::buildBatchOp(PendingOp& op, const BatchOp& change) {
    switch (change.kind) {
        case BatchOp::Kind::AddUser: return writeUser(op, change.row);
        case BatchOp::Kind::AddFriendship: return addMissingDirections(op, change.a, change.b);
        case BatchOp::Kind::RemoveFriendship:
            return removePresentDirections(op, change.a, change.b);
    }
    return Status(StatusCode::InvalidArgument, path_ + ": unknown change kind");
}

Status DurableStore::applyBatch(std::span<const BatchOp> ops) {
    const std::unique_lock<SharedLatch> lock(latch_);
    Status status = refuseWrite();
    if (!status.ok() || ops.empty()) {
        return status;
    }
    status = checkBatchFits(ops);
    if (!status.ok()) {
        return status;
    }
    return buildAndCommitBatch(ops);
}

Status DurableStore::checkBatchFits(std::span<const BatchOp> ops) {
    Status status = validateBatch(ops);
    std::uint64_t userInserts = 0;
    std::uint64_t friendInserts = 0;
    for (const BatchOp& change : ops) {
        userInserts += change.kind == BatchOp::Kind::AddUser ? 1 : 0;
        friendInserts += change.kind == BatchOp::Kind::AddFriendship ? 2 : 0;
    }
    const auto clamp = [](std::uint64_t n) {
        return static_cast<std::uint16_t>(std::min<std::uint64_t>(n, 0xFFFF));
    };
    if (status.ok()) {
        status = refuseFullIndex(TreeKind::Users, clamp(userInserts));
    }
    if (status.ok()) {
        status = refuseFullIndex(TreeKind::Friends, clamp(friendInserts));
    }
    if (status.ok()) {
        status = checkpointIfDue();
    }
    return status;
}

Status DurableStore::buildAndCommitBatch(std::span<const BatchOp> ops) {
    // Every build step below edits the in-memory index, and new pages are
    // deferred, so restoring this copy undoes a refused build completely.
    IndexState saved = saveIndexState();
    PendingOp::Limits limits;
    limits.dataPages = pool_->frameCount() - kTxnFrameReserve;
    limits.indexPages = indexPool_->frameCount() - kTxnFrameReserve;
    limits.what = "transaction";
    limits.dataDisk = &*disk_;
    limits.indexDisk = &*indexDisk_;
    PendingOp op(*pool_, *indexPool_, indexMeta_, limits);
    Status status = Status::okStatus();
    for (const BatchOp& change : ops) {
        status = buildBatchOp(op, change);
        if (!status.ok()) {
            break;
        }
    }
    if (status.ok()) {
        status = writeIndexMeta(op);
    }
    if (!status.ok()) {
        restoreIndexState(std::move(saved));
        return status;
    }
    Result<BatchStats> written = commitGroup(op);
    if (!written.ok()) {
        return poison(written.status());
    }
    indexMeta_ = op.meta();
    lastBatch_ = written.value();
    return Status::okStatus();
}

// Each record is synced before the next is written, so at most one record of
// the group is ever unsynced and the torn-tail rule of the log holds as for
// single changes; the pool frames take the images only after the closing
// record is synced, so the data file never holds a page of an open group.
// The frames of new pages are claimed before the first record is written, so
// once the closing record is synced only copies into pinned frames remain and
// a durable group is never reported as failed.
Result<BatchStats> DurableStore::commitGroup(PendingOp& op) {
    const Status claimed = op.materialize();
    if (!claimed.ok()) {
        return claimed;
    }
    // Ascending page ids, as for one record; data page 0 comes first, so it
    // is in the first record, whose LSN writeIndexMeta bound the index to.
    const std::vector<PendingOp::Touched*> pages = op.sortedPages();
    const std::size_t records = (pages.size() + kWalMaxImages - 1) / kWalMaxImages;
    const Lsn first = log_->nextLsn();
    for (std::size_t r = 0; r < records; ++r) {
        const Lsn lsn = first + r;
        const std::size_t begin = r * kWalMaxImages;
        const std::size_t end = std::min(pages.size(), begin + kWalMaxImages);
        const std::vector<PageImage> images =
            PendingOp::sealImages(std::span(pages).subspan(begin, end - begin), lsn);
        const bool last = r + 1 == records;
        Result<Lsn> appended = log_->append(images, !last);
        if (!appended.ok()) {
            return appended.status();
        }
        Status status = last ? crashAt(CrashPoint::TxnAfterLastRecordWrite) : Status::okStatus();
        if (status.ok()) {
            status = log_->flushTo(appended.value());
        }
        if (status.ok() && r == 0) {
            status = crashAt(CrashPoint::TxnAfterFirstRecordSync);
        }
        if (!status.ok()) {
            return status;
        }
    }
    const Status status = crashAt(CrashPoint::TxnAfterCommitSync);
    if (!status.ok()) {
        return status;
    }
    op.installImages();
    return BatchStats{records, op.dataPages(), op.indexPages()};
}

BatchStats DurableStore::lastBatch() const {
    const std::shared_lock<SharedLatch> lock(latch_);
    return lastBatch_;
}

Result<Shippable> DurableStore::shipRecords(Lsn from, std::size_t maxBytes) {
    const std::shared_lock<SharedLatch> lock(latch_);
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    return log_->readShippable(from, maxBytes);
}

Result<DurableStore::DataSnapshot> DurableStore::snapshotData() {
    const std::shared_lock<SharedLatch> lock(latch_);
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    // Read through the pool, not the file: committed pages stay dirty in the
    // pool until a checkpoint, and the shared latch keeps every writer out
    // while the pages are copied, so they are the state at nextLsn - 1.
    DataSnapshot snapshot;
    snapshot.nextLsn = log_->nextLsn();
    const PageId pages = disk_->pageCount();
    snapshot.bytes.resize(static_cast<std::size_t>(pages) * kPageSize);
    for (PageId id = 0; id < pages; ++id) {
        Result<PageGuard> page = pool_->fetchPage(id);
        if (!page.ok()) {
            return page.status();
        }
        const ConstPageSpan bytes = page.value().constData();
        std::ranges::copy(std::as_bytes(bytes),
                          reinterpret_cast<std::byte*>(snapshot.bytes.data()) +
                              static_cast<std::size_t>(id) * kPageSize);
    }
    return snapshot;
}

Lsn DurableStore::nextLsn() const {
    const std::shared_lock<SharedLatch> lock(latch_);
    return log_ ? log_->nextLsn() : 0;
}

Status DurableStore::writeRefusal() const {
    const std::shared_lock<SharedLatch> lock(latch_);
    return refuseWrite();
}

Status DurableStore::reopenAfterApply(std::vector<UserRow>* rowsOut) {
    Status status = openIndexFile();
    if (!status.ok()) {
        return status;
    }
    // lastRecovery_ stays what open reported: it is read without the latch,
    // so only open may set it.
    return openPoolAndIndex(true, rowsOut).status();
}

Status DurableStore::applyShipped(std::string_view bytes, std::vector<UserRow>* rowsOut) {
    const std::unique_lock<SharedLatch> lock(latch_);
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    // A batch that does not end with a closing record would leave a group
    // open in this log, so it is refused before anything is written.
    Result<std::vector<ShippedRecord>> records = splitShipped(bytes);
    if (!records.ok()) {
        return Status(StatusCode::InvalidArgument, path_ + ": " + records.status().message());
    }
    if (records.value().empty() || records.value().back().more) {
        return Status(StatusCode::InvalidArgument,
                      path_ + ": a shipped batch must end with the closing record of a group");
    }
    // Every record is checked before the checkpoint and the index removal,
    // so a batch that appendRaw would refuse anywhere leaves the store as it
    // was and still taking writes.
    const Status checked = log_->checkShipped(bytes, records.value());
    if (!checked.ok()) {
        return checked;
    }
    // Redo refuses a data image more than one page past the end of the file
    // as it grows (recovery.cpp), so the same walk runs here first; the
    // index images are skipped there, because the index is rebuilt.
    PageId end = disk_->pageCount();
    for (const PageId id : shippedImageIds(bytes, records.value())) {
        if (isIndexPageId(id)) {
            continue;
        }
        if (id > end) {
            return Status(StatusCode::Corruption,
                          path_ + ": a shipped record names data page " + std::to_string(id) +
                              " past the end of the file (" + std::to_string(end) + " pages)");
        }
        if (id == end) {
            ++end;
        }
    }
    const Status applied = applyShippedUnlocked(bytes, records.value(), rowsOut);
    return applied.ok() ? applied : poison(applied);
}

// The recover-and-reopen path of open, so a follower applies shipped records
// exactly as it would replay them after a crash, and is crash-safe at every
// step: a crash leaves either no shipped record or synced records whose
// closed groups the next open replays and whose trailing open group, if any,
// it cuts.
Status DurableStore::applyShippedUnlocked(std::string_view bytes,
                                          const std::vector<ShippedRecord>& records,
                                          std::vector<UserRow>* rowsOut) {
    // The checkpoint leaves no dirty page, so the pools can be dropped below.
    Status status = runCheckpoint();
    if (!status.ok()) {
        return status;
    }
    // The leader's index images describe the leader's index file, not this
    // one, so this store's index is removed before any of them reaches the
    // log and is rebuilt from the records at the reopen; a crash from here on
    // reopens with no index file, so redo skips those images.
    indexPool_.reset();
    indexDisk_.reset();
    status = removeFileIfExists(indexPath_);
    if (status.ok()) {
        status = syncParentDirectory(indexPath_);
    }
    if (status.ok()) {
        status = appendShipped(bytes, records);
    }
    if (status.ok()) {
        status = replayShipped();
    }
    if (!status.ok()) {
        return status;
    }
    return reopenAfterApply(rowsOut);
}

// Each record is synced before the next is written, as commitGroup does, so
// a crash anywhere in a batch leaves at most its last written record torn and
// WriteAheadLog::open never finds a hole before a later record; a batch
// written whole and synced once could persist later records without earlier
// ones after a power loss, which open refuses as Corruption.
// post: the shipped records appended to the log and synced
Status DurableStore::appendShipped(std::string_view bytes,
                                   const std::vector<ShippedRecord>& records) {
    for (std::size_t r = 0; r < records.size(); ++r) {
        const ShippedRecord& record = records[r];
        Result<Lsn> appended = log_->appendRaw(bytes.substr(record.offset, record.length));
        if (!appended.ok()) {
            return appended.status();
        }
        Status status = log_->flushTo(appended.value());
        if (status.ok() && r == 0 && records.size() > 1) {
            status = crashAt(CrashPoint::ReplAfterFirstRecordSync);
        }
        if (!status.ok()) {
            return status;
        }
    }
    return crashAt(CrashPoint::ReplAfterLogSync);
}

// post: the data file reopened and the log replayed into it, then reset
Status DurableStore::replayShipped() {
    pool_.reset();
    disk_.reset();
    Result<DiskManager> disk = DiskManager::openForRecovery(path_);
    if (!disk.ok()) {
        return disk.status();
    }
    disk_.emplace(std::move(disk).value());
    Result<RecoveryReport> report = recoverStore(*disk_, nullptr, *log_);
    if (!report.ok()) {
        return report.status();
    }
    const Status status = crashAt(CrashPoint::ReplAfterReplay);
    return status.ok() ? resetLog() : status;
}

Status DurableStore::installSnapshot(const std::string& snapshotPath, Lsn nextLsn,
                                     std::vector<UserRow>* rowsOut) {
    const std::unique_lock<SharedLatch> lock(latch_);
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    // The snapshot is synced and read back whole before anything of the
    // store is touched, so a damaged transfer is refused with the store
    // unchanged and usable.
    {
        Result<UniqueFd> file = openRegularFile(snapshotPath, O_RDONLY);
        if (!file.ok()) {
            return file.status();
        }
        const Status synced = syncFile(file.value().get(), snapshotPath);
        if (!synced.ok()) {
            return synced;
        }
        Result<DiskManager> disk = DiskManager::openReadOnly(snapshotPath);
        if (!disk.ok()) {
            return disk.status();
        }
        BufferPool pool(disk.value(), options_.cacheBytes);
        Result<StoreContents> contents =
            readStoreContents(pool, disk.value().pageCount(), snapshotPath);
        if (!contents.ok()) {
            return contents.status();
        }
        if (contents.value().maxPageLsn >= nextLsn) {
            return Status(StatusCode::Corruption,
                          snapshotPath + ": page LSN " +
                              std::to_string(contents.value().maxPageLsn) +
                              " is not below the snapshot LSN " + std::to_string(nextLsn));
        }
    }
    const Status installed = installSnapshotUnlocked(snapshotPath, nextLsn, rowsOut);
    return installed.ok() ? installed : poison(installed);
}

// Every step leaves a store that opens: until the rename the old data file
// is checkpointed and needs no log, after it the snapshot's pages all carry
// LSNs below nextLsn, and a missing log is recreated at open after the
// largest page LSN either way.
Status DurableStore::installSnapshotUnlocked(const std::string& snapshotPath, Lsn nextLsn,
                                             std::vector<UserRow>* rowsOut) {
    Status status = runCheckpoint();
    if (!status.ok()) {
        return status;
    }
    releaseFiles();
    log_.reset();
    status = removeFileIfExists(indexPath_);
    if (status.ok()) {
        status = removeFileIfExists(walPath_);
    }
    if (status.ok()) {
        status = syncParentDirectory(walPath_);
    }
    if (status.ok()) {
        status = crashAt(CrashPoint::SnapshotAfterWalUnlink);
    }
    if (status.ok()) {
        status = replaceFileAtomically(snapshotPath, path_);
    }
    if (status.ok()) {
        status = crashAt(CrashPoint::SnapshotAfterRename);
    }
    if (status.ok()) {
        status = WriteAheadLog::createAtomically(walPath_, nextLsn);
    }
    if (!status.ok()) {
        return status;
    }
    Result<WriteAheadLog> log = WriteAheadLog::open(walPath_);
    if (!log.ok()) {
        return log.status();
    }
    log_.emplace(std::move(log).value());
    Result<DiskManager> disk = DiskManager::openForRecovery(path_);
    if (!disk.ok()) {
        return disk.status();
    }
    disk_.emplace(std::move(disk).value());
    return reopenAfterApply(rowsOut);
}

Status DurableStore::checkpoint() {
    const std::unique_lock<SharedLatch> lock(latch_);
    return checkpointUnlocked();
}

Status DurableStore::checkpointUnlocked() {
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
    const std::unique_lock<SharedLatch> lock(latch_);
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
        if (!reopened.ok()) {
            return poison(Status(written.code(), written.message() +
                                                     "; reopening the data file then failed: " +
                                                     reopened.message()));
        }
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
    const std::unique_lock<SharedLatch> lock(latch_);
    if (closed_) {
        return Status(StatusCode::InvalidArgument, path_ + ": the store is closed");
    }
    const Status checkpointed = checkpointUnlocked();
    releaseFiles();
    log_.reset();
    lock_.reset();
    closed_ = true;
    return checkpointed;
}

Result<std::vector<UserRow>> DurableStore::readAll() {
    const std::shared_lock<SharedLatch> lock(latch_);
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

Status DurableStore::verifyIndex() {
    const std::shared_lock<SharedLatch> lock(latch_);
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    Result<StoreContents> contents = readStoreContents(*pool_, disk_->pageCount(), path_);
    if (!contents.ok()) {
        return contents.status();
    }
    const IndexCheck check{*pool_, *indexPool_, indexMeta_, options_.indexMaxHeight, path_,
                           indexPath_};
    return verifyIndexAgainst(check, contents.value());
}

DurableStore::PoolStats DurableStore::poolStats() const {
    const std::shared_lock<SharedLatch> lock(latch_);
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
    const std::shared_lock<SharedLatch> lock(latch_);
    return indexDisk_ ? indexDisk_->pageCount() : 0;
}

std::uint64_t DurableStore::userCount() const {
    const std::shared_lock<SharedLatch> lock(latch_);
    return userCount_;
}

std::uint64_t DurableStore::friendRecordCount() const {
    const std::shared_lock<SharedLatch> lock(latch_);
    return friendRecordCount_;
}

std::uint64_t DurableStore::logRecordCount() const {
    const std::shared_lock<SharedLatch> lock(latch_);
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
