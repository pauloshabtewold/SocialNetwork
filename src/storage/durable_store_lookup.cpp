#include "storage/durable_store.h"

#include <algorithm>
#include <shared_mutex>

#include "storage/slotted_page.h"

// The lookups of the durable store over either path: the B+ trees of
// <path>.idx or a scan of the record pages; the contract is in
// durable_store.h. Each public lookup holds the store latch shared until its
// result is built; the ByIndex and ByScan helpers take no latch.

namespace graphstore::storage {

namespace {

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

Result<std::optional<UserRow>> DurableStore::findUser(std::uint64_t id, LookupPath path) {
    const std::shared_lock<SharedLatch> lock(latch_);
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    return path == LookupPath::Index ? findUserByIndex(id) : findUserByScan(id);
}

Result<std::vector<std::uint64_t>> DurableStore::friendsOf(std::uint64_t id, LookupPath path) {
    const std::shared_lock<SharedLatch> lock(latch_);
    const Status refused = refuseWrite();
    if (!refused.ok()) {
        return refused;
    }
    return path == LookupPath::Index ? friendsOfByIndex(id) : friendsOfByScan(id);
}

Result<bool> DurableStore::isFriend(std::uint64_t userId, std::uint64_t friendId,
                                    LookupPath path) {
    const std::shared_lock<SharedLatch> lock(latch_);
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
    // The text is pinned by tests/storage/m7_lookup_text_test.cpp; it is built
    // only on the error branches so a hit allocates no message.
    const auto points = [&] {
        return indexPath_ + ": user " + std::to_string(id) + " points at page " +
               std::to_string(at.page) + " slot " + std::to_string(at.slot);
    };
    if (at.page == 0 || at.page >= disk_->pageCount()) {
        return Status(StatusCode::Corruption, points() + ", past the user pages of " + path_);
    }
    Result<PageGuard> page = pool_->fetchPage(at.page);
    if (!page.ok()) {
        return page.status();
    }
    if (pageType(page.value().constData()) != PageType::UserRecords) {
        return Status(StatusCode::Corruption, points() + ", which is not a user records page");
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
                      points() + ", which holds user " + std::to_string(row.value().id));
    }
    return std::optional<UserRow>(std::move(row).value());
}

// The friends of one user are one key range of the friendships tree, in
// ascending friend id order. 16 entries is a design default: the measured
// dataset averages 10 friend records per user, so one reservation serves the
// typical call where growing from one entry would allocate five times.
Result<std::vector<std::uint64_t>> DurableStore::friendsOfByIndex(std::uint64_t id) {
    std::vector<std::uint64_t> friends;
    friends.reserve(16);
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

}  // namespace graphstore::storage
