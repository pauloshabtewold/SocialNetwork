#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "storage/btree.h"
#include "storage/buffer_pool.h"
#include "storage/disk_manager.h"
#include "storage/index_file.h"
#include "storage/page.h"
#include "storage/status.h"
#include "support/graph_fixture.h"
#include "btree_test_support.h"

namespace {

using graphstore::storage::BTree;
using graphstore::storage::BufferPool;
using graphstore::storage::ConstPageSpan;
using graphstore::storage::DiskManager;
using graphstore::storage::IndexKey;
using graphstore::storage::IndexValue;
using graphstore::storage::kIndexPageFlag;
using graphstore::storage::kPageSize;
using graphstore::storage::NodeAccess;
using graphstore::storage::PageId;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::PoolNodeReader;
using graphstore::storage::putU64;
using graphstore::storage::Result;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::TreeKind;
using graphstore::storage::TreeRoot;
using graphstore::test::TempDir;
using graphstore::test::btree::leafChain;
using graphstore::test::btree::MemoryNodes;
using graphstore::test::btree::nodeLevel;
using graphstore::test::btree::PageBytes;
using graphstore::test::btree::usersKey;
using graphstore::test::btree::usersValue;

// Users leaves hold 224 entries and users internal nodes 253 separators, so a
// bulk build of more than 224 * 253 = 56672 keys has height 3.
constexpr std::uint64_t kUsersLeafCapacity = 224;
constexpr std::uint64_t kHeightThreeKeys = 57000;
constexpr std::size_t kIndexPoolFrames = 16;

// The node name text nodeName gives a flagged id, written out here:
// "index page <n> (page id <id>)".
std::string flaggedName(PageId id) {
    return "index page " + std::to_string(id & ~kIndexPageFlag) + " (page id " +
           std::to_string(id) + ")";
}

// post: a users tree of ids 0, 2, 4, ... (count keys) bulk built in nodes
TreeRoot bulkUsers(const BTree& tree, MemoryNodes& nodes, std::uint64_t count) {
    std::vector<IndexKey> keys;
    std::vector<std::byte> values;
    keys.reserve(count);
    for (std::uint64_t i = 0; i < count; ++i) {
        const std::uint64_t id = i * 2;
        keys.push_back(usersKey(id));
        const IndexValue value = usersValue(id);
        values.insert(values.end(), value.begin(), value.end());
    }
    TreeRoot root;
    const Status built = tree.bulkBuild(nodes, root, keys, values);
    EXPECT_TRUE(built.ok()) << built.message();
    return root;
}

// Writes every node of nodes to an index-style page file (first id
// kIndexPageFlag) with sealed checksums; page 0 is a sealed IndexMeta page.
void writeIndexFile(const std::filesystem::path& path, const MemoryNodes& nodes) {
    std::uint64_t pages = 1;
    for (const auto& [id, bytes] : nodes.pages) {
        pages = std::max<std::uint64_t>(pages, (id & ~kIndexPageFlag) + 1);
    }
    std::vector<std::byte> file(pages * kPageSize, std::byte{0});
    {
        PageSpan meta(file.data(), kPageSize);
        graphstore::storage::initPage(meta, kIndexPageFlag, PageType::IndexMeta);
        graphstore::storage::sealChecksum(meta);
    }
    for (const auto& [id, bytes] : nodes.pages) {
        std::byte* at = file.data() + (id & ~kIndexPageFlag) * kPageSize;
        std::copy(bytes.begin(), bytes.end(), at);
        graphstore::storage::sealChecksum(PageSpan(at, kPageSize));
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(file.data()),
              static_cast<std::streamsize>(file.size()));
}

DiskManager openIndexDisk(const std::filesystem::path& path) {
    auto disk = DiskManager::openReadOnly(path.string(), kIndexPageFlag);
    EXPECT_TRUE(disk.ok()) << disk.status().message();
    return std::move(disk).value();
}

// Forwards read to a PoolNodeReader and keeps NodeAccess's own view, so a
// descent through it reads copies the way lookups did before view existed.
class ReadOnlyReference : public NodeAccess {
public:
    explicit ReadOnlyReference(BufferPool& pool) : reader_(pool) {}
    Status read(PageId id, PageSpan out) override { return reader_.read(id, out); }
    Result<PageSpan> modify(PageId id) override { return reader_.modify(id); }
    Result<PageSpan> create(PageType type) override { return reader_.create(type); }

private:
    PoolNodeReader reader_;
};

// M-002-S4-pnvy
TEST(M7_NodeView, M_002_S4_pnvy_viewSpanIsThePoolFrameAndHoldsOnePin) {
    const BTree tree(TreeKind::Users, 4);
    MemoryNodes nodes;
    const TreeRoot root = bulkUsers(tree, nodes, kUsersLeafCapacity * 3);
    ASSERT_EQ(root.height, 2u);
    const std::vector<PageId> leaves = leafChain(nodes, root.root);
    ASSERT_EQ(leaves.size(), 3u);

    TempDir dir;
    const std::filesystem::path idx = dir.path() / "view.idx";
    writeIndexFile(idx, nodes);
    DiskManager disk = openIndexDisk(idx);
    BufferPool pool(disk, kIndexPoolFrames * kPageSize);

    std::array<std::byte, kPageSize> scratch{};
    {
        PoolNodeReader reader(pool);
        auto first = reader.view(leaves[0], PageSpan(scratch));
        ASSERT_TRUE(first.ok()) << first.status().message();
        const ConstPageSpan firstSpan = first.value();
        EXPECT_EQ(firstSpan.size(), kPageSize);
        EXPECT_NE(firstSpan.data(), scratch.data()) << "view copied into scratch";
        EXPECT_EQ(pool.pinCount(leaves[0]), 1u) << "the viewed page holds one pin";
        {
            auto frame = pool.fetchPage(leaves[0]);
            ASSERT_TRUE(frame.ok()) << frame.status().message();
            EXPECT_EQ(firstSpan.data(), frame.value().constData().data())
                << "the view span lies in the page's pool frame";
        }
        EXPECT_EQ(pool.pinCount(leaves[0]), 1u);

        auto second = reader.view(leaves[1], PageSpan(scratch));
        ASSERT_TRUE(second.ok()) << second.status().message();
        EXPECT_EQ(pool.pinCount(leaves[0]), 0u) << "the next view drops the previous pin";
        EXPECT_EQ(pool.pinCount(leaves[1]), 1u);

        const Status copied = reader.read(leaves[2], PageSpan(scratch));
        ASSERT_TRUE(copied.ok()) << copied.message();
        EXPECT_EQ(pool.pinCount(leaves[1]), 0u) << "read drops the held view pin";
        EXPECT_EQ(pool.pinCount(leaves[2]), 0u) << "read pins only for the copy";

        auto third = reader.view(leaves[2], PageSpan(scratch));
        ASSERT_TRUE(third.ok()) << third.status().message();
        EXPECT_EQ(pool.pinCount(leaves[2]), 1u);
    }
    EXPECT_EQ(pool.pinCount(leaves[0]), 0u);
    EXPECT_EQ(pool.pinCount(leaves[1]), 0u);
    EXPECT_EQ(pool.pinCount(leaves[2]), 0u) << "destroying the reader drops its pin";
}

// M-002-S4-pnvy
TEST(M7_NodeView, M_002_S4_pnvy_heightThreeLookupsThroughSixteenFramesMatchReadDescent) {
    const BTree tree(TreeKind::Users, 4);
    MemoryNodes nodes;
    const TreeRoot root = bulkUsers(tree, nodes, kHeightThreeKeys);
    ASSERT_EQ(root.height, 3u);
    ASSERT_EQ(nodeLevel(nodes.pages.at(root.root)), 2u);

    TempDir dir;
    const std::filesystem::path idx = dir.path() / "tall.idx";
    writeIndexFile(idx, nodes);

    // Stored ids are even; odd ids and ids past the end are absent.
    std::vector<std::uint64_t> asked;
    for (std::uint64_t id = 0; id < kHeightThreeKeys * 2 + 50; id += 37) {
        asked.push_back(id);
    }

    DiskManager viewDisk = openIndexDisk(idx);
    BufferPool viewPool(viewDisk, kIndexPoolFrames * kPageSize);
    DiskManager readDisk = openIndexDisk(idx);
    BufferPool readPool(readDisk, kIndexPoolFrames * kPageSize);
    ASSERT_EQ(viewPool.frameCount(), kIndexPoolFrames);

    PoolNodeReader viewReader(viewPool);
    ReadOnlyReference readReader(readPool);
    for (std::uint64_t id : asked) {
        auto viewed = tree.find(viewReader, root, usersKey(id));
        // A failed lookup here, PoolFull included, means the view path pins
        // more than one page per reader.
        ASSERT_TRUE(viewed.ok()) << "id " << id << ": " << viewed.status().message();
        auto read = tree.find(readReader, root, usersKey(id));
        ASSERT_TRUE(read.ok()) << "id " << id << ": " << read.status().message();
        const bool stored = id % 2 == 0 && id < kHeightThreeKeys * 2;
        ASSERT_EQ(viewed.value().has_value(), stored) << "id " << id;
        if (stored) {
            EXPECT_EQ(*viewed.value(), usersValue(id)) << "id " << id;
        }
        EXPECT_EQ(viewed.value(), read.value()) << "id " << id;
    }
    const BufferPool::Stats viewStats = viewPool.stats();
    const BufferPool::Stats readStats = readPool.stats();
    EXPECT_EQ(viewStats.hits, readStats.hits);
    EXPECT_EQ(viewStats.misses, readStats.misses);
    EXPECT_GT(viewStats.misses, 0u);
}

// Links the last leaf of a bulk-built ring back to leaves[backTo] and checks
// that scanFrom from key 0 stops with Corruption naming that leaf.
void expectRingCorruption(std::uint64_t leafCount, std::size_t backTo) {
    const BTree tree(TreeKind::Users, 4);
    MemoryNodes nodes;
    const TreeRoot root = bulkUsers(tree, nodes, kUsersLeafCapacity * leafCount);
    const std::vector<PageId> leaves = leafChain(nodes, root.root);
    ASSERT_EQ(leaves.size(), leafCount);
    putU64(nodes.pages.at(leaves.back()), 40, leaves[backTo]);

    std::uint64_t seen = 0;
    const std::uint64_t cap = kUsersLeafCapacity * (leafCount + 2);
    const Status scanned =
        tree.scanFrom(nodes, root, usersKey(0), [&](IndexKey, std::span<const std::byte>) {
            return ++seen < cap;
        });
    ASSERT_LT(seen, cap) << "the scan went round the ring without stopping";
    EXPECT_EQ(scanned.code(), StatusCode::Corruption) << scanned.message();
    const std::string expected = "next-leaf link returns to " + flaggedName(leaves[backTo]);
    EXPECT_NE(scanned.message().find(expected), std::string::npos)
        << scanned.message() << "\nexpected to contain: " << expected;
}

// M-002-S5-pnvy
TEST(M7_NodeView, M_002_S5_pnvy_ringOfThreeLeavesIsCorruption) {
    expectRingCorruption(3, 0);
}

// M-002-S5-pnvy
TEST(M7_NodeView, M_002_S5_pnvy_ringOfTwelveLeavesIsCorruption) {
    // Back to the first leaf (seen among the first eight) and to the tenth
    // (seen only after more than eight leaves).
    expectRingCorruption(12, 0);
    expectRingCorruption(12, 9);
}

}  // namespace
