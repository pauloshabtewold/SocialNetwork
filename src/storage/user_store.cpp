#include "storage/user_store.h"

#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>

#include "storage/buffer_pool.h"
#include "storage/disk_manager.h"
#include "storage/file_util.h"
#include "storage/index_file.h"
#include "storage/page.h"
#include "storage/wal.h"

// Record encoding and the save and load passes over a store file; the file and
// record layouts are in user_store.h.

namespace graphstore::storage {

namespace {

struct MetaCounts {
    std::uint64_t users = 0;
    std::uint64_t friendships = 0;
    std::uint64_t pageLsn = 0;
};

std::string pageMessage(const std::string& path, PageId id, const std::string& detail) {
    return path + ": page " + std::to_string(id) + ": " + detail;
}

Status notAGraphStoreFile(const std::string& path) {
    return Status(StatusCode::NotAGraphStoreFile, path + ": not a GraphStore file");
}

// Appends records to pages of one type, starting a new page when the current
// one is full. Each page is released as soon as it is full, so a pool of one
// frame is enough.
class RecordPageWriter {
public:
    RecordPageWriter(BufferPool& pool, PageType type) : pool_(pool), type_(type) {}

    // post: the record is in a dirty page of type_, or an error is returned
    Status append(std::span<const std::byte> record) {
        if (current_ && insertInto(*current_, record)) {
            return Status::okStatus();
        }
        current_.reset();
        Result<PageGuard> fresh = pool_.newPage(type_);
        if (!fresh.ok()) {
            return fresh.status();
        }
        current_.emplace(std::move(fresh).value());
        SlottedPage::format(current_->data());
        if (!insertInto(*current_, record)) {
            return Status(StatusCode::RecordTooLarge,
                          "record of " + std::to_string(record.size()) +
                              " bytes does not fit in an empty page");
        }
        return Status::okStatus();
    }

    // post: the last page is unpinned
    void finish() { current_.reset(); }

private:
    static bool insertInto(PageGuard& guard, std::span<const std::byte> record) {
        SlottedPage page(guard.data());
        if (!page.insert(record).ok()) {
            return false;
        }
        guard.markDirty();
        return true;
    }

    BufferPool& pool_;
    PageType type_;
    std::optional<PageGuard> current_;
};

Status writeMeta(BufferPool& pool, std::uint64_t users, std::uint64_t friendships) {
    Result<PageGuard> meta = pool.newPage(PageType::Meta);
    if (!meta.ok()) {
        return meta.status();
    }
    const PageSpan page = meta.value().data();
    std::ranges::copy(std::as_bytes(std::span(kStoreMagic)), page.begin() + kMetaMagicOffset);
    putU32(page, kMetaVersionOffset, kStoreFormatVersion);
    putU32(page, kMetaPageSizeOffset, static_cast<std::uint32_t>(kPageSize));
    putU64(page, kMetaUserCountOffset, users);
    putU64(page, kMetaFriendCountOffset, friendships);
    meta.value().markDirty();
    return Status::okStatus();
}

Status writeRecords(BufferPool& pool, const std::vector<UserRow>& rows) {
    RecordPageWriter users(pool, PageType::UserRecords);
    for (const UserRow& row : rows) {
        const Status status = users.append(encodeUserRecord(row));
        if (!status.ok()) {
            return status;
        }
    }
    users.finish();
    RecordPageWriter friendships(pool, PageType::FriendRecords);
    for (const UserRow& row : rows) {
        for (std::uint64_t friendId : row.friends) {
            const Status status = friendships.append(encodeFriendRecord(row.id, friendId));
            if (!status.ok()) {
                return status;
            }
        }
    }
    friendships.finish();
    return Status::okStatus();
}

// post: the meta counts; page 0 must pass its checksum before its type and
//       magic are trusted to tell a foreign file from a damaged one
Result<MetaCounts> readMeta(BufferPool& pool, const std::string& path) {
    Result<PageGuard> fetched = pool.fetchPage(0);
    if (!fetched.ok()) {
        return fetched.status();
    }
    const ConstPageSpan page = fetched.value().constData();
    const bool magicMatches = std::ranges::equal(
        std::as_bytes(std::span(kStoreMagic)), page.subspan(kMetaMagicOffset, kStoreMagic.size()));
    if (pageType(page) != PageType::Meta || !magicMatches) {
        return notAGraphStoreFile(path);
    }
    const std::uint32_t version = getU32(page, kMetaVersionOffset);
    if (version != kStoreFormatVersion) {
        return Status(StatusCode::UnsupportedFormat,
                      path + ": unsupported format version " + std::to_string(version));
    }
    const std::uint32_t pageSize = getU32(page, kMetaPageSizeOffset);
    if (pageSize != kPageSize) {
        return Status(StatusCode::UnsupportedFormat,
                      path + ": unsupported page size " + std::to_string(pageSize));
    }
    return MetaCounts{getU64(page, kMetaUserCountOffset), getU64(page, kMetaFriendCountOffset),
                      pageLsn(page)};
}

// Decodes record pages in file order into rows and records where each record
// and page lives.
class RecordPageReader {
public:
    // post: decoding fails as soon as either record total would pass meta
    RecordPageReader(const std::string& path, const MetaCounts& meta) : path_(path), meta_(meta) {
        contents_.maxPageLsn = meta.pageLsn;
    }

    // pre: pages are passed in ascending id order, so every user is decoded before
    //      any friendship that names it
    Status decodePage(PageId id, PageSpan data) {
        const PageType type = pageType(data);
        if (type == PageType::UserRecords && seenFriendPage_) {
            return corruption(id, "user records page after a friendship records page");
        }
        if (type != PageType::UserRecords && type != PageType::FriendRecords) {
            return corruption(id, "unexpected page type " +
                                      std::to_string(static_cast<std::uint16_t>(type)));
        }
        seenFriendPage_ = seenFriendPage_ || type == PageType::FriendRecords;
        (type == PageType::UserRecords ? contents_.userPages : contents_.friendPages).push_back(id);
        if (pageLsn(data) > contents_.maxPageLsn) {
            contents_.maxPageLsn = pageLsn(data);
            contents_.maxPageLsnPage = id;
        }
        const SlottedPage page(data);
        const Status layout = page.validate();
        if (!layout.ok()) {
            return Status(layout.code(), pageMessage(path_, id, layout.message()));
        }
        for (std::uint16_t slot = 0; slot < page.slotCount(); ++slot) {
            Result<std::span<const std::byte>> record = page.read(slot);
            if (!record.ok()) {
                return Status(record.status().code(),
                              pageMessage(path_, id, record.status().message()));
            }
            const Status decoded = type == PageType::UserRecords
                                       ? decodeUser(id, slot, record.value())
                                       : decodeFriendship(id, slot, record.value());
            if (!decoded.ok()) {
                return decoded;
            }
        }
        return Status::okStatus();
    }

    // post: Ok when the record totals equal the meta counts
    Status checkTotals() const {
        const std::size_t users = contents_.rows.size();
        if (users != meta_.users || friendships_ != meta_.friendships) {
            return Status(StatusCode::Corruption,
                          path_ + ": the store holds " + std::to_string(users) +
                              " user records and " + std::to_string(friendships_) +
                              " friendship records but its meta page records " +
                              std::to_string(meta_.users) + " and " +
                              std::to_string(meta_.friendships));
        }
        return Status::okStatus();
    }

    StoreContents takeContents() { return std::move(contents_); }

private:
    Status corruption(PageId id, const std::string& detail) const {
        return Status(StatusCode::Corruption, pageMessage(path_, id, detail));
    }

    Status malformed(PageId id, std::uint16_t slot, const char* kind) const {
        return corruption(id, "malformed " + std::string(kind) + " record in slot " +
                                  std::to_string(slot));
    }

    Status pastMetaCount(PageId id, std::uint16_t slot, const char* kind,
                         std::uint64_t count) const {
        return corruption(id, std::string(kind) + " record in slot " + std::to_string(slot) +
                                  " is past the " + std::to_string(count) + " " + kind +
                                  " records the meta page records");
    }

    Status decodeUser(PageId id, std::uint16_t slot, std::span<const std::byte> record) {
        Result<UserRow> decoded = decodeUserRecord(record, path_, id, slot);
        if (!decoded.ok()) {
            return decoded.status();
        }
        std::vector<UserRow>& rows = contents_.rows;
        if (rows.size() >= meta_.users) {
            return pastMetaCount(id, slot, "user", meta_.users);
        }
        UserRow row = std::move(decoded).value();
        rowIndex_.emplace(row.id, rows.size());
        rows.push_back(std::move(row));
        contents_.userLocations.push_back({id, slot});
        return Status::okStatus();
    }

    Status decodeFriendship(PageId id, std::uint16_t slot, std::span<const std::byte> record) {
        if (record.size() != kFriendRecordBytes) {
            return malformed(id, slot, "friendship");
        }
        if (friendships_ >= meta_.friendships) {
            return pastMetaCount(id, slot, "friendship", meta_.friendships);
        }
        const std::uint64_t userId = getU64(record, 0);
        const auto it = rowIndex_.find(userId);
        if (it == rowIndex_.end()) {
            return corruption(id, "friendship of unknown user " + std::to_string(userId));
        }
        const std::uint64_t friendId = getU64(record, 8);
        contents_.rows[it->second].friends.push_back(friendId);
        contents_.friendLocations.push_back({userId, friendId, {id, slot}});
        ++friendships_;
        return Status::okStatus();
    }

    const std::string& path_;
    MetaCounts meta_;
    bool seenFriendPage_ = false;
    StoreContents contents_;
    std::unordered_map<std::uint64_t, std::size_t> rowIndex_;
    std::uint64_t friendships_ = 0;
};

// post: the meta page and every record are written to a fresh file at path
//       and synced; the file is closed on return
Status writeSnapshotFile(const std::string& path, const std::vector<UserRow>& rows,
                         std::size_t cacheBytes) {
    Result<DiskManager> created = DiskManager::createExclusive(path);
    if (!created.ok()) {
        return created.status();
    }
    DiskManager& disk = created.value();
    BufferPool pool(disk, cacheBytes);

    std::uint64_t friendships = 0;
    for (const UserRow& row : rows) {
        friendships += row.friends.size();
    }
    Status status = writeMeta(pool, rows.size(), friendships);
    if (status.ok()) {
        status = writeRecords(pool, rows);
    }
    if (status.ok()) {
        status = pool.flushAll();
    }
    if (status.ok()) {
        status = disk.sync();
    }
    return status;
}

Status runStep(const std::function<Status(SnapshotStep)>& afterStep, SnapshotStep step) {
    return afterStep ? afterStep(step) : Status::okStatus();
}

}  // namespace

std::vector<std::byte> encodeUserRecord(const UserRow& row) {
    std::vector<std::byte> record(kUserRecordFixedBytes + row.name.size());
    putU64(record, 0, row.id);
    putU64(record, 8, row.birthYear);
    putU64(record, 16, row.zip);
    putU32(record, 24, static_cast<std::uint32_t>(row.name.size()));
    std::ranges::copy(std::as_bytes(std::span(row.name)),
                      record.begin() + kUserRecordFixedBytes);
    return record;
}

Result<UserRow> decodeUserRecord(std::span<const std::byte> record, const std::string& path,
                                 PageId page, std::uint16_t slot) {
    if (record.size() < kUserRecordFixedBytes ||
        getU32(record, 24) != record.size() - kUserRecordFixedBytes) {
        return Status(StatusCode::Corruption,
                      pageMessage(path, page, "malformed user record in slot " +
                                                  std::to_string(slot)));
    }
    UserRow row;
    row.id = getU64(record, 0);
    row.birthYear = getU64(record, 8);
    row.zip = getU64(record, 16);
    // char may alias any object, so the name bytes are read as chars in one
    // assign instead of one push_back per byte.
    const std::span<const std::byte> name = record.subspan(kUserRecordFixedBytes);
    row.name.assign(reinterpret_cast<const char*>(name.data()), name.size());
    return row;
}

std::array<std::byte, kFriendRecordBytes> encodeFriendRecord(std::uint64_t userId,
                                                             std::uint64_t friendId) {
    std::array<std::byte, kFriendRecordBytes> record{};
    putU64(record, 0, userId);
    putU64(record, 8, friendId);
    return record;
}

Status checkRecordSizes(const std::string& path, const std::vector<UserRow>& rows) {
    for (const UserRow& row : rows) {
        if (row.name.size() > kMaxNameBytes) {
            return Status(StatusCode::RecordTooLarge,
                          path + ": user " + std::to_string(row.id) + ": record of " +
                              std::to_string(kUserRecordFixedBytes + row.name.size()) +
                              " bytes exceeds the " + std::to_string(kMaxRecordSize) +
                              "-byte record limit");
        }
    }
    return Status::okStatus();
}

Status writeSnapshotAtomically(const std::string& path, const std::vector<UserRow>& rows,
                               std::size_t cacheBytes,
                               const std::function<Status(SnapshotStep)>& afterStep) {
    const std::string tempPath = path + ".tmp";
    // A stale temp file, or a symlink planted at its name, is unlinked itself;
    // createExclusive then refuses anything that appears there before it.
    Status status = removeFileIfExists(tempPath);
    if (!status.ok()) {
        return status;
    }
    status = writeSnapshotFile(tempPath, rows, cacheBytes);
    if (!status.ok()) {
        // The first error is the one reported; the previous store at path is
        // untouched either way.
        static_cast<void>(removeFileIfExists(tempPath));
        return status;
    }
    status = runStep(afterStep, SnapshotStep::TempSynced);
    if (!status.ok()) {
        return status;
    }
    // The index describes the records being replaced, so it goes before the
    // temp file can be renamed to path.
    const std::string indexPath = indexPathFor(path);
    const Result<bool> indexExists = pathExists(indexPath);
    if (!indexExists.ok()) {
        static_cast<void>(removeFileIfExists(tempPath));
        return indexExists.status();
    }
    if (indexExists.value()) {
        status = removeFileIfExists(indexPath);
        if (status.ok()) {
            status = syncParentDirectory(indexPath);
        }
        if (!status.ok()) {
            static_cast<void>(removeFileIfExists(tempPath));
            return status;
        }
    }
    status = runStep(afterStep, SnapshotStep::IndexRemoved);
    if (!status.ok()) {
        return status;
    }
    status = replaceFileAtomically(tempPath, path);
    if (!status.ok()) {
        // Removes the temp file when the rename failed; after a rename whose
        // directory sync failed nothing is left under that name.
        static_cast<void>(removeFileIfExists(tempPath));
        return status;
    }
    return runStep(afterStep, SnapshotStep::Renamed);
}

Status saveUsers(const std::string& path, const std::vector<UserRow>& rows,
                 std::size_t cacheBytes) {
    // Checked before anything is written, so the one failure the caller
    // causes by input never touches the previous store.
    Status status = checkRecordSizes(path, rows);
    if (!status.ok()) {
        return status;
    }
    status = refuseNonRegularPath(path);
    if (!status.ok()) {
        return status;
    }
    const std::string walPath = walPathFor(path);
    const Result<bool> walExists = pathExists(walPath);
    if (!walExists.ok()) {
        return walExists.status();
    }
    if (walExists.value()) {
        return Status(StatusCode::InvalidArgument,
                      walPath + ": a write-ahead log exists; write this store through DurableStore");
    }
    return writeSnapshotAtomically(path, rows, cacheBytes);
}

Result<std::vector<UserRow>> loadUsers(const std::string& path, std::size_t cacheBytes) {
    const std::string walPath = walPathFor(path);
    const Result<bool> logged = logFileHasRecords(walPath);
    if (!logged.ok()) {
        return logged.status();
    }
    if (logged.value()) {
        return Status(StatusCode::NeedsRecovery,
                      walPath + ": holds write-ahead log records; open the store with "
                                "DurableStore to recover them");
    }
    Result<DiskManager> opened = DiskManager::openReadOnly(path);
    if (!opened.ok()) {
        // A size that is not a whole number of pages is the only Corruption
        // open reports; it is read as a foreign file.
        if (opened.status().code() == StatusCode::Corruption) {
            return notAGraphStoreFile(path);
        }
        return opened.status();
    }
    DiskManager& disk = opened.value();
    BufferPool pool(disk, cacheBytes);
    Result<StoreContents> contents = readStoreContents(pool, disk.pageCount(), path);
    if (!contents.ok()) {
        return contents.status();
    }
    return std::move(contents.value().rows);
}

Result<StoreContents> readStoreContents(BufferPool& pool, PageId pageCount,
                                        const std::string& path) {
    if (pageCount == 0) {
        return notAGraphStoreFile(path);
    }
    Result<MetaCounts> meta = readMeta(pool, path);
    if (!meta.ok()) {
        return meta.status();
    }
    RecordPageReader reader(path, meta.value());
    for (PageId id = 1; id < pageCount; ++id) {
        Result<PageGuard> fetched = pool.fetchPage(id);
        if (!fetched.ok()) {
            return fetched.status();
        }
        const Status decoded = reader.decodePage(id, fetched.value().data());
        if (!decoded.ok()) {
            return decoded;
        }
    }
    const Status totals = reader.checkTotals();
    if (!totals.ok()) {
        return totals;
    }
    return reader.takeContents();
}

}  // namespace graphstore::storage
