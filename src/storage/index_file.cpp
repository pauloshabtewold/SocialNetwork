#include "storage/index_file.h"

#include <algorithm>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "storage/disk_manager.h"
#include "storage/file_util.h"

// The index meta page, the record digest and the build of a fresh index file
// from the records; the layouts are in index_file.h.

namespace graphstore::storage {

namespace {

constexpr std::uint64_t kGoldenGamma = 0x9E3779B97F4A7C15;

// The splitmix64 finalizer: every input bit reaches every output bit, so
// terms of nearby ids and locations do not cancel in the sum.
std::uint64_t mix(std::uint64_t x) {
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9;
    x ^= x >> 27;
    x *= 0x94D049BB133111EB;
    x ^= x >> 31;
    return x;
}

void putRoot(PageSpan page, std::size_t offset, const TreeRoot& root) {
    putU64(page, offset, root.root);
    putU16(page, offset + 8, root.height);
    putU64(page, offset + 16, root.entries);
}

TreeRoot getRoot(ConstPageSpan page, std::size_t offset) {
    return {getU64(page, offset), getU16(page, offset + 8), getU64(page, offset + 16)};
}

// The sequential writer of a bulk build: one page pinned at a time, so a pool
// of a single frame would do. A span stays valid until the next call.
class PoolNodeWriter : public NodeAccess {
public:
    explicit PoolNodeWriter(BufferPool& pool) : pool_(pool) {}

    Status read(PageId id, PageSpan out) override {
        current_.reset();
        Result<PageGuard> fetched = pool_.fetchPage(id);
        if (!fetched.ok()) {
            return fetched.status();
        }
        std::ranges::copy(fetched.value().constData(), out.begin());
        return Status::okStatus();
    }

    Result<PageSpan> modify(PageId id) override {
        current_.reset();
        Result<PageGuard> fetched = pool_.fetchPage(id);
        if (!fetched.ok()) {
            return fetched.status();
        }
        current_.emplace(std::move(fetched).value());
        current_->markDirty();
        return current_->data();
    }

    Result<PageSpan> create(PageType type) override {
        current_.reset();
        Result<PageGuard> created = pool_.newPage(type);
        if (!created.ok()) {
            return created.status();
        }
        current_.emplace(std::move(created).value());
        return current_->data();
    }

    // post: no page is pinned
    void finish() { current_.reset(); }

private:
    BufferPool& pool_;
    std::optional<PageGuard> current_;
};

Status buildTrees(NodeAccess& access, const StoreContents& contents, IndexMeta& meta) {
    std::vector<IndexKey> userKeys;
    std::vector<std::byte> userValues;
    userKeys.reserve(contents.rows.size());
    userValues.reserve(contents.rows.size() * valueWidth(TreeKind::Users));
    for (std::size_t i = 0; i < contents.rows.size(); ++i) {
        userKeys.push_back({contents.rows[i].id, 0});
        const IndexValue value = encodeLocation(contents.userLocations[i]);
        userValues.insert(userValues.end(), value.begin(), value.end());
    }
    Status status = BTree(TreeKind::Users, kMaxIndexHeight)
                        .bulkBuild(access, meta.users, userKeys, userValues);
    if (!status.ok()) {
        return status;
    }
    return BTree(TreeKind::Friends, kMaxIndexHeight)
        .bulkBuild(access, meta.friends, sortedFriendKeys(contents), {});
}

// post: path holds the complete index file of contents, synced; the file is
//       closed on return
Status writeIndexFile(const std::string& path, const StoreContents& contents, Lsn dataMetaLsn,
                      std::size_t cacheBytes) {
    Result<DiskManager> created = DiskManager::createExclusive(path, kIndexPageFlag);
    if (!created.ok()) {
        return created.status();
    }
    DiskManager& disk = created.value();
    BufferPool pool(disk, cacheBytes);
    // The meta page is page 0, so it is allocated before any node; it is
    // filled last, once both roots are known.
    {
        Result<PageGuard> meta = pool.newPage(PageType::IndexMeta);
        if (!meta.ok()) {
            return meta.status();
        }
    }
    IndexMeta meta;
    meta.boundDataLsn = dataMetaLsn;
    meta.userCount = contents.rows.size();
    meta.friendCount = contents.friendLocations.size();
    meta.recordDigest = recordDigest(contents);
    PoolNodeWriter writer(pool);
    Status status = buildTrees(writer, contents, meta);
    writer.finish();
    if (!status.ok()) {
        return status;
    }
    {
        Result<PageGuard> page = pool.fetchPage(indexPageId(0));
        if (!page.ok()) {
            return page.status();
        }
        encodeIndexMeta(page.value().data(), meta);
        page.value().markDirty();
    }
    status = pool.flushAll();
    if (status.ok()) {
        status = disk.sync();
    }
    return status;
}

Status runStep(const std::function<Status(IndexBuildStep)>& afterStep, IndexBuildStep step) {
    return afterStep ? afterStep(step) : Status::okStatus();
}

}  // namespace

std::string indexPathFor(const std::string& storePath) {
    return storePath + ".idx";
}

std::uint64_t userDigestTerm(std::uint64_t id, RecordLocation at) {
    return mix(mix(id + 1 * kGoldenGamma) ^ ((at.page << 16) | at.slot));
}

std::uint64_t friendDigestTerm(std::uint64_t userId, std::uint64_t friendId) {
    return mix(mix(userId + 2 * kGoldenGamma) ^ friendId);
}

std::uint64_t recordDigest(const StoreContents& contents) {
    // Unsigned arithmetic wraps, which is the intended sum.
    std::uint64_t digest = 0;
    for (std::size_t i = 0; i < contents.rows.size(); ++i) {
        digest += userDigestTerm(contents.rows[i].id, contents.userLocations[i]);
    }
    for (const FriendRecordLocation& location : contents.friendLocations) {
        digest += friendDigestTerm(location.userId, location.friendId);
    }
    return digest;
}

std::vector<IndexKey> sortedFriendKeys(const StoreContents& contents) {
    std::vector<IndexKey> keys;
    keys.reserve(contents.friendLocations.size());
    for (const FriendRecordLocation& location : contents.friendLocations) {
        keys.push_back({location.userId, location.friendId});
    }
    std::ranges::sort(keys);
    return keys;
}

IndexValue encodeLocation(RecordLocation at) {
    IndexValue value(valueWidth(TreeKind::Users));
    putU64(value, 0, at.page);
    putU16(value, 8, at.slot);
    return value;
}

RecordLocation decodeLocation(std::span<const std::byte> value) {
    return {getU64(value, 0), getU16(value, 8)};
}

Result<IndexMeta> decodeIndexMeta(ConstPageSpan page, const std::string& idxPath) {
    const bool magicMatches = std::ranges::equal(
        std::as_bytes(std::span(kIndexMagic)), page.subspan(kIndexMagicOffset, kIndexMagic.size()));
    if (pageType(page) != PageType::IndexMeta || !magicMatches) {
        return Status(StatusCode::Corruption, idxPath + ": not a GraphStore index file");
    }
    const std::uint32_t version = getU32(page, kIndexVersionOffset);
    if (version != kIndexFormatVersion) {
        return Status(StatusCode::UnsupportedFormat,
                      idxPath + ": unsupported index format version " + std::to_string(version));
    }
    const std::uint32_t pageSize = getU32(page, kIndexPageSizeOffset);
    if (pageSize != kPageSize) {
        return Status(StatusCode::UnsupportedFormat,
                      idxPath + ": unsupported page size " + std::to_string(pageSize));
    }
    IndexMeta meta;
    meta.boundDataLsn = getU64(page, kIndexBoundLsnOffset);
    meta.userCount = getU64(page, kIndexUserCountOffset);
    meta.friendCount = getU64(page, kIndexFriendCountOffset);
    meta.users = getRoot(page, kIndexUsersRootOffset);
    meta.friends = getRoot(page, kIndexFriendsRootOffset);
    meta.recordDigest = getU64(page, kIndexDigestOffset);
    return meta;
}

void encodeIndexMeta(PageSpan page, const IndexMeta& meta) {
    std::ranges::copy(std::as_bytes(std::span(kIndexMagic)), page.begin() + kIndexMagicOffset);
    putU32(page, kIndexVersionOffset, kIndexFormatVersion);
    putU32(page, kIndexPageSizeOffset, static_cast<std::uint32_t>(kPageSize));
    putU64(page, kIndexBoundLsnOffset, meta.boundDataLsn);
    putU64(page, kIndexUserCountOffset, meta.userCount);
    putU64(page, kIndexFriendCountOffset, meta.friendCount);
    putRoot(page, kIndexUsersRootOffset, meta.users);
    putRoot(page, kIndexFriendsRootOffset, meta.friends);
    putU64(page, kIndexDigestOffset, meta.recordDigest);
}

PoolNodeReader::PoolNodeReader(BufferPool& pool) : pool_(pool) {}

Status PoolNodeReader::read(PageId id, PageSpan out) {
    held_.reset();
    Result<PageGuard> fetched = pool_.fetchPage(id);
    if (!fetched.ok()) {
        return fetched.status();
    }
    std::ranges::copy(fetched.value().constData(), out.begin());
    return Status::okStatus();
}

// A reader holds at most one index pin, because the previous pin is released
// before every fetch: N reader threads pin at most N index frames through
// view, so a pool of kMaxIndexImages frames reaches PoolFull through lookups
// only with that many readers at once. The span is read without the pool
// latch, which buffer_pool.h allows for the bytes of a pinned frame.
Result<ConstPageSpan> PoolNodeReader::view(PageId id, PageSpan) {
    held_.reset();
    Result<PageGuard> fetched = pool_.fetchPage(id);
    if (!fetched.ok()) {
        return fetched.status();
    }
    held_.emplace(std::move(fetched).value());
    return held_->constData();
}

Result<PageSpan> PoolNodeReader::modify(PageId id) {
    return Status(StatusCode::InvalidArgument,
                  "a lookup cannot change " + nodeName(id) + " of the index");
}

Result<PageSpan> PoolNodeReader::create(PageType) {
    return Status(StatusCode::InvalidArgument, "a lookup cannot create an index page");
}

Status buildIndexFile(const std::string& storePath, const StoreContents& contents,
                      Lsn dataMetaLsn, std::size_t cacheBytes,
                      const std::function<Status(IndexBuildStep)>& afterStep) {
    const std::string indexPath = indexPathFor(storePath);
    const std::string tempPath = indexPath + ".tmp";
    // A stale temp file, or a symlink planted at its name, is unlinked itself;
    // createExclusive then refuses anything that appears there before it.
    Status status = removeFileIfExists(tempPath);
    if (!status.ok()) {
        return status;
    }
    status = writeIndexFile(tempPath, contents, dataMetaLsn, cacheBytes);
    if (!status.ok()) {
        // The first error is the one reported; the index at indexPath is
        // untouched either way.
        static_cast<void>(removeFileIfExists(tempPath));
        return status;
    }
    status = runStep(afterStep, IndexBuildStep::TempSynced);
    if (!status.ok()) {
        return status;
    }
    status = replaceFileAtomically(tempPath, indexPath);
    if (!status.ok()) {
        static_cast<void>(removeFileIfExists(tempPath));
        return status;
    }
    return runStep(afterStep, IndexBuildStep::Renamed);
}

}  // namespace graphstore::storage
