#include "storage/index_verify.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

#include "storage/btree.h"

// The check of an index file against the records it indexes; the contract is
// in index_verify.h.

namespace graphstore::storage {

namespace {

Status indexDiffers(const IndexCheck& check, const std::string& what) {
    return Status(StatusCode::Corruption, check.indexPath + ": " + what);
}

Status verifyUsersIndex(const IndexCheck& check, NodeAccess& reader,
                        const StoreContents& contents) {
    std::string difference;
    std::size_t next = 0;
    auto missing = [&](std::size_t i) {
        return "user " + std::to_string(contents.rows[i].id) + " is missing from the users index";
    };
    const Status status = BTree(TreeKind::Users, check.maxHeight).scanFrom(
        reader, check.meta.users, {0, 0}, [&](IndexKey key, std::span<const std::byte> value) {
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
        return indexFileError(check.storePath, check.indexPath, status);
    }
    if (difference.empty() && next < contents.rows.size()) {
        difference = missing(next);
    }
    return difference.empty() ? Status::okStatus() : indexDiffers(check, difference);
}

Status verifyFriendsIndex(const IndexCheck& check, NodeAccess& reader,
                          const StoreContents& contents) {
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
    const Status status = BTree(TreeKind::Friends, check.maxHeight).scanFrom(
        reader, check.meta.friends, {0, 0}, [&](IndexKey key, std::span<const std::byte>) {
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
        return indexFileError(check.storePath, check.indexPath, status);
    }
    if (difference.empty() && next < expected.size()) {
        difference = missing(next);
    }
    return difference.empty() ? Status::okStatus() : indexDiffers(check, difference);
}

// The meta page on file is what the next open trusts, so it must hold what
// the last mutation committed and match the records.
Status verifyIndexMeta(const IndexCheck& check, const StoreContents& contents) {
    Result<PageGuard> metaPage = check.indexPool.fetchPage(indexPageId(0));
    if (!metaPage.ok()) {
        return metaPage.status();
    }
    Result<IndexMeta> stored = decodeIndexMeta(metaPage.value().constData(), check.indexPath);
    if (!stored.ok()) {
        return stored.status();
    }
    if (stored.value() != check.meta) {
        return indexDiffers(check, "the meta page differs from the last committed mutation");
    }
    if (check.meta.userCount != contents.rows.size() ||
        check.meta.friendCount != contents.friendLocations.size()) {
        return indexDiffers(check, "the meta page records " + std::to_string(check.meta.userCount) +
                            " users and " + std::to_string(check.meta.friendCount) +
                            " friendship records but the store holds " +
                            std::to_string(contents.rows.size()) + " and " +
                            std::to_string(contents.friendLocations.size()));
    }
    Result<Lsn> dataLsn = dataMetaLsn(check.dataPool);
    if (!dataLsn.ok()) {
        return dataLsn.status();
    }
    if (check.meta.boundDataLsn != dataLsn.value()) {
        return indexDiffers(check, "the meta page is bound to LSN " +
                            std::to_string(check.meta.boundDataLsn) +
                            " but data page 0 carries LSN " + std::to_string(dataLsn.value()));
    }
    const std::uint64_t digest = recordDigest(contents);
    if (check.meta.recordDigest != digest) {
        return indexDiffers(check, "the meta page records digest " +
                            std::to_string(check.meta.recordDigest) + " but the records give " +
                            std::to_string(digest));
    }
    return Status::okStatus();
}

}  // namespace

std::string pairText(std::uint64_t userId, std::uint64_t friendId) {
    return std::to_string(userId) + "-" + std::to_string(friendId);
}

Status indexFileError(const std::string& storePath, const std::string& indexPath,
                      const Status& cause) {
    if (cause.ok() || cause.message().starts_with(storePath)) {
        return cause;
    }
    return Status(cause.code(), indexPath + ": " + cause.message());
}

Result<Lsn> dataMetaLsn(BufferPool& dataPool) {
    Result<PageGuard> page = dataPool.fetchPage(0);
    if (!page.ok()) {
        return page.status();
    }
    return pageLsn(page.value().constData());
}

// Keys are compared before the tree structure, so a key missing from a leaf
// is named even though it also breaks the tree's entry total.
Status verifyIndexAgainst(const IndexCheck& check, const StoreContents& contents) {
    PoolNodeReader reader(check.indexPool);
    Status status = verifyUsersIndex(check, reader, contents);
    if (status.ok()) {
        status = verifyFriendsIndex(check, reader, contents);
    }
    if (!status.ok()) {
        return status;
    }
    status = BTree(TreeKind::Users, check.maxHeight).verify(reader, check.meta.users);
    if (status.ok()) {
        status = BTree(TreeKind::Friends, check.maxHeight).verify(reader, check.meta.friends);
    }
    if (!status.ok()) {
        return indexFileError(check.storePath, check.indexPath, status);
    }
    return verifyIndexMeta(check, contents);
}

}  // namespace graphstore::storage
