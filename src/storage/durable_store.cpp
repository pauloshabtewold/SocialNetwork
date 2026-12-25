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

// The pages one mutation touches: each is pinned in the pool and changed only
// in a scratch copy, so a failed append or sync leaves the pool untouched. At
// most kWalMaxImages pages, reserved up front so the scratch spans handed out
// stay valid for the whole mutation.
class DurableStore::PendingOp {
public:
    struct Touched {
        PageGuard guard;
        PageImage image;
    };

    explicit PendingOp(BufferPool& pool) : pool_(pool) { pages_.reserve(kWalMaxImages); }

    // post: the scratch copy of page id, the same one when id is touched again
    Result<PageSpan> touch(PageId id) {
        if (std::optional<PageSpan> found = find(id)) {
            return *found;
        }
        const Status room = checkRoom();
        if (!room.ok()) {
            return room;
        }
        Result<PageGuard> fetched = pool_.fetchPage(id);
        if (!fetched.ok()) {
            return fetched.status();
        }
        return keep(std::move(fetched).value());
    }

    // post: the scratch copy of a fresh page of type at the end of the file
    Result<PageSpan> touchNew(PageType type) {
        const Status room = checkRoom();
        if (!room.ok()) {
            return room;
        }
        Result<PageGuard> created = pool_.newPage(type);
        if (!created.ok()) {
            return created.status();
        }
        return keep(std::move(created).value());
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

private:
    Status checkRoom() const {
        if (pages_.size() == kWalMaxImages) {
            return Status(StatusCode::InvalidArgument,
                          "a mutation touches more than " + std::to_string(kWalMaxImages) +
                              " pages");
        }
        return Status::okStatus();
    }

    PageSpan keep(PageGuard guard) {
        PageImage image;
        image.id = guard.pageId();
        std::ranges::copy(guard.constData(), image.bytes.begin());
        pages_.push_back({std::move(guard), image});
        return PageSpan(pages_.back().image.bytes);
    }

    BufferPool& pool_;
    std::vector<Touched> pages_;
};

std::size_t DurableStore::FriendKeyHash::operator()(const FriendKey& key) const {
    const std::size_t a = std::hash<std::uint64_t>{}(key.userId);
    const std::size_t b = std::hash<std::uint64_t>{}(key.friendId);
    // Boost's hash_combine mixing step.
    return a ^ (b + 0x9e3779b9u + (a << 6) + (a >> 2));
}

DurableStore::DurableStore(OpenKey, std::string path, DurableOptions options)
    : path_(std::move(path)), walPath_(walPathFor(path_)), options_(options) {}

Result<std::unique_ptr<DurableStore>> DurableStore::open(const std::string& path,
                                                         DurableOptions options) {
    // A mutation pins every page it touches at once, so a pool with fewer
    // frames than the largest record could fail a pin halfway.
    if (options.cacheBytes / kPageSize < kWalMaxImages) {
        return Status(StatusCode::InvalidArgument,
                      path + ": a durable store needs a cache of at least " +
                          std::to_string(kWalMaxImages) + " pages, not " +
                          std::to_string(options.cacheBytes) + " bytes");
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
    status = recoverIfNeeded();
    if (!status.ok()) {
        return status;
    }
    return openPoolAndIndex();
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
    Result<RecoveryReport> report = recoverStore(*disk_, *log_);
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

Status DurableStore::openPoolAndIndex() {
    pool_.emplace(*disk_, options_.cacheBytes);
    pool_->attachLog(*log_);
    Result<StoreContents> contents = readStoreContents(*pool_, disk_->pageCount(), path_);
    if (!contents.ok()) {
        return contents.status();
    }
    return buildIndex(contents.value());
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
    PendingOp op(*pool_);
    const Status built = build(op);
    if (!built.ok()) {
        return poison(built);
    }
    const Status committed = commit(op);
    return committed.ok() ? committed : poison(committed);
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
    Status status = Status::okStatus();
    bool inserted = false;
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
            status = SlottedPage(last.value()).insert(record).status();
            inserted = true;
        }
    }
    if (!inserted) {
        status = insertIntoNewUserPage(op, record);
    }
    if (!status.ok()) {
        return status;
    }
    ++userCount_;
    return writeMetaCounts(op);
}

// User pages must stay before every friend page, so a new user page takes the
// id right after the last user page: the first friend page is copied to a new
// page at the end of the file and its slot is reformatted (an empty one is
// reformatted in place). One extra image keeps the version-1 page order.
Status DurableStore::insertIntoNewUserPage(PendingOp& op, std::span<const std::byte> record) {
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
    const Status inserted = SlottedPage(target.value()).insert(record).status();
    if (!inserted.ok()) {
        return inserted;
    }
    userPages_.push_back(newId);
    return Status::okStatus();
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
    // Ascending page ids, so replay extends the file one page at a time.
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
// the data file is synced, so a crash at any step still recovers.
Status DurableStore::runCheckpoint() {
    Status status = pool_->flushAll();
    if (status.ok()) {
        status = crashAt(CrashPoint::CheckpointAfterFlush);
    }
    if (status.ok()) {
        status = disk_->sync();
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
    // The checkpoint left the pool clean and the log empty, so the snapshot
    // needs neither; both are reopened on whichever file the rename left.
    pool_.reset();
    disk_.reset();
    const Status written =
        writeSnapshotAtomically(path_, rows, options_.cacheBytes, [this](SnapshotStep step) {
            return crashAt(step == SnapshotStep::TempSynced
                               ? CrashPoint::ReplaceAfterSnapshotTempSync
                               : CrashPoint::ReplaceAfterSnapshotRename);
        });
    const Status reopened = reopenData();
    if (!written.ok()) {
        return poison(written);
    }
    return reopened.ok() ? reopened : poison(reopened);
}

Status DurableStore::reopenData() {
    Result<DiskManager> disk = DiskManager::openForRecovery(path_);
    if (!disk.ok()) {
        return disk.status();
    }
    disk_.emplace(std::move(disk).value());
    return openPoolAndIndex();
}

Status DurableStore::close() {
    if (closed_) {
        return Status(StatusCode::InvalidArgument, path_ + ": the store is closed");
    }
    const Status checkpointed = checkpoint();
    pool_.reset();
    disk_.reset();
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

Result<std::optional<UserRow>> DurableStore::findUser(std::uint64_t, LookupPath) {
    return Status(StatusCode::InvalidArgument, "findUser is not implemented");
}

Result<std::vector<std::uint64_t>> DurableStore::friendsOf(std::uint64_t, LookupPath) {
    return Status(StatusCode::InvalidArgument, "friendsOf is not implemented");
}

Result<bool> DurableStore::isFriend(std::uint64_t, std::uint64_t, LookupPath) {
    return Status(StatusCode::InvalidArgument, "isFriend is not implemented");
}

Status DurableStore::verifyIndex() {
    return Status(StatusCode::InvalidArgument, "verifyIndex is not implemented");
}

DurableStore::PoolStats DurableStore::poolStats() const {
    return {};
}

std::uint64_t DurableStore::indexPageCount() const {
    return 0;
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
