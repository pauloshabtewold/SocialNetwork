#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <numeric>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "storage/btree.h"
#include "storage/page.h"
#include "storage/status.h"
#include "btree_test_support.h"

namespace {

using graphstore::storage::BTree;
using graphstore::storage::getU64;
using graphstore::storage::IndexKey;
using graphstore::storage::IndexValue;
using graphstore::storage::kIndexPageFlag;
using graphstore::storage::PageId;
using graphstore::storage::PageType;
using graphstore::storage::pageType;
using graphstore::storage::putU64;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::TreeKind;
using graphstore::storage::TreeRoot;
using graphstore::test::btree::leafChain;
using graphstore::test::btree::MemoryNodes;
using graphstore::test::btree::nodeCount;
using graphstore::test::btree::nodeLevel;
using graphstore::test::btree::nodeNextOrLeftmost;
using graphstore::test::btree::PageBytes;
using graphstore::test::btree::usersKey;
using graphstore::test::btree::usersValue;

// Users leaf entries: 8-byte key then 10-byte value, from byte 48;
// (4096 - 48) / 18 = 224 entries per leaf.
constexpr std::size_t kUsersLeafEntry = 18;
constexpr std::size_t kUsersLeafCapacity = 224;

using UsersModel = std::map<std::uint64_t, IndexValue>;
using Scanned = std::vector<std::pair<IndexKey, IndexValue>>;

std::uint64_t leafKeyAt(const PageBytes& leaf, std::size_t index) {
    return getU64(leaf, 48 + index * kUsersLeafEntry);
}

void setLeafKeyAt(PageBytes& leaf, std::size_t index, std::uint64_t key) {
    putU64(leaf, 48 + index * kUsersLeafEntry, key);
}

Status insertUser(const BTree& tree, MemoryNodes& nodes, TreeRoot& root, std::uint64_t id) {
    const IndexValue value = usersValue(id);
    return tree.insert(nodes, root, usersKey(id), value);
}

Scanned scanAll(const BTree& tree, MemoryNodes& nodes, const TreeRoot& root, IndexKey from,
                std::size_t limit = SIZE_MAX) {
    Scanned out;
    const Status scanned =
        tree.scanFrom(nodes, root, from, [&](IndexKey key, std::span<const std::byte> value) {
            out.emplace_back(key, IndexValue(value.begin(), value.end()));
            return out.size() < limit;
        });
    EXPECT_TRUE(scanned.ok()) << scanned.message();
    return out;
}

Scanned modelFrom(const UsersModel& model, std::uint64_t from, std::size_t limit = SIZE_MAX) {
    Scanned out;
    for (auto it = model.lower_bound(from); it != model.end() && out.size() < limit; ++it) {
        out.emplace_back(usersKey(it->first), it->second);
    }
    return out;
}

void expectFind(const BTree& tree, MemoryNodes& nodes, const TreeRoot& root,
                const UsersModel& model, std::uint64_t id) {
    auto found = tree.find(nodes, root, usersKey(id));
    ASSERT_TRUE(found.ok()) << found.status().message();
    auto it = model.find(id);
    if (it == model.end()) {
        EXPECT_FALSE(found.value().has_value()) << "id " << id;
    } else {
        ASSERT_TRUE(found.value().has_value()) << "id " << id;
        EXPECT_EQ(*found.value(), it->second) << "id " << id;
    }
}

void expectVerifyOk(const BTree& tree, MemoryNodes& nodes, const TreeRoot& root) {
    const Status verified = tree.verify(nodes, root);
    EXPECT_TRUE(verified.ok()) << verified.message();
}

// post: a users tree holding ids first..last, inserted in ascending order
void buildAscending(const BTree& tree, MemoryNodes& nodes, TreeRoot& root, UsersModel& model,
                    std::uint64_t first, std::uint64_t last) {
    const Status init = tree.initEmpty(nodes, root);
    ASSERT_TRUE(init.ok()) << init.message();
    for (std::uint64_t id = first; id <= last; ++id) {
        const Status inserted = insertUser(tree, nodes, root, id);
        ASSERT_TRUE(inserted.ok()) << "id " << id << ": " << inserted.message();
        model.emplace(id, usersValue(id));
    }
}

bool messageNamesOneOf(const std::string& message, std::initializer_list<PageId> ids) {
    return std::any_of(ids.begin(), ids.end(), [&](PageId id) {
        return message.find(std::to_string(id)) != std::string::npos;
    });
}

// M-001-S3-jjoa
TEST(BTree, M_001_S3_jjoa_bplx_denseIdsFillLeavesAndBoundPagesPerInsert) {
    const BTree tree(TreeKind::Users, 2);
    MemoryNodes nodes;
    TreeRoot root;
    ASSERT_TRUE(tree.initEmpty(nodes, root).ok());
    UsersModel model;
    for (std::uint64_t id = 0; id <= 1000; ++id) {
        const std::uint16_t heightBefore = root.height;
        nodes.resetCounts();
        const Status inserted = insertUser(tree, nodes, root, id);
        ASSERT_TRUE(inserted.ok()) << "id " << id << ": " << inserted.message();
        model.emplace(id, usersValue(id));
        // Height 2 is maxHeight here, so the bound is 2h - 1 = 3; below it 2h + 1.
        const std::size_t bound = heightBefore == 2 ? 3u : 2u * heightBefore + 1u;
        EXPECT_LE(nodes.touched(), bound) << "id " << id << " at height " << heightBefore;
    }
    EXPECT_EQ(root.height, 2u);
    EXPECT_EQ(root.entries, 1001u);

    const std::vector<PageId> leaves = leafChain(nodes, root.root);
    std::vector<std::size_t> counts;
    for (PageId leaf : leaves) {
        counts.push_back(nodeCount(nodes.pages.at(leaf)));
    }
    const std::vector<std::size_t> expected{224, 224, 224, 224, 105};
    EXPECT_EQ(counts, expected);

    for (std::uint64_t id = 0; id <= 1001; ++id) {
        expectFind(tree, nodes, root, model, id);
    }
    EXPECT_EQ(scanAll(tree, nodes, root, usersKey(0)), modelFrom(model, 0));
    expectVerifyOk(tree, nodes, root);
}

// M-001-S3-jjoa
TEST(BTree, M_001_S3_jjoa_bplx_insertInsideFullLeafSplitsItInHalfAndLinksIt) {
    const BTree tree(TreeKind::Users, 3);
    MemoryNodes nodes;
    TreeRoot root;
    ASSERT_TRUE(tree.initEmpty(nodes, root).ok());
    UsersModel model;
    // Even ids 0..518: the first leaf fills with 0..446 (224 keys), 448 starts
    // the second leaf.
    for (std::uint64_t id = 0; id <= 518; id += 2) {
        ASSERT_TRUE(insertUser(tree, nodes, root, id).ok()) << "id " << id;
        model.emplace(id, usersValue(id));
    }
    const std::vector<PageId> before = leafChain(nodes, root.root);
    ASSERT_EQ(before.size(), 2u);
    const PageId oldLeaf = before[0];
    const PageId oldNext = before[1];
    ASSERT_EQ(nodeCount(nodes.pages.at(oldLeaf)), kUsersLeafCapacity);
    ASSERT_EQ(leafKeyAt(nodes.pages.at(oldLeaf), 223), 446u);

    nodes.resetCounts();
    ASSERT_TRUE(insertUser(tree, nodes, root, 1).ok());
    model.emplace(1, usersValue(1));

    const std::vector<PageId> after = leafChain(nodes, root.root);
    ASSERT_EQ(after.size(), 3u);
    EXPECT_EQ(after[0], oldLeaf);
    EXPECT_EQ(after[2], oldNext);
    const PageId newLeaf = after[1];
    EXPECT_NE(std::find(nodes.created.begin(), nodes.created.end(), newLeaf), nodes.created.end());
    EXPECT_EQ(nodeNextOrLeftmost(nodes.pages.at(oldLeaf)), newLeaf);
    EXPECT_EQ(nodeNextOrLeftmost(nodes.pages.at(newLeaf)), oldNext);

    const std::size_t left = nodeCount(nodes.pages.at(oldLeaf));
    const std::size_t right = nodeCount(nodes.pages.at(newLeaf));
    EXPECT_EQ(left + right, 225u);
    EXPECT_EQ(std::min(left, right), 112u);
    EXPECT_EQ(std::max(left, right), 113u);
    ASSERT_GT(left, 0u);
    ASSERT_GT(right, 0u);
    EXPECT_LT(leafKeyAt(nodes.pages.at(oldLeaf), left - 1), leafKeyAt(nodes.pages.at(newLeaf), 0));

    for (std::uint64_t id = 0; id <= 520; ++id) {
        expectFind(tree, nodes, root, model, id);
    }
    EXPECT_EQ(scanAll(tree, nodes, root, usersKey(0)), modelFrom(model, 0));
    expectVerifyOk(tree, nodes, root);
}

// M-001-S4-jjoa
TEST(BTree, M_001_S4_jjoa_bplx_erasingAWholeLeafKeepsItLinkedAndEmpty) {
    const BTree tree(TreeKind::Users, 3);
    MemoryNodes nodes;
    TreeRoot root;
    UsersModel model;
    buildAscending(tree, nodes, root, model, 0, 999);
    const std::vector<PageId> before = leafChain(nodes, root.root);
    ASSERT_EQ(before.size(), 5u);
    ASSERT_EQ(nodeCount(nodes.pages.at(before[1])), kUsersLeafCapacity);
    ASSERT_EQ(leafKeyAt(nodes.pages.at(before[1]), 0), 224u);

    for (std::uint64_t id = 224; id <= 447; ++id) {
        auto erased = tree.erase(nodes, root, usersKey(id));
        ASSERT_TRUE(erased.ok()) << erased.status().message();
        EXPECT_TRUE(erased.value()) << "id " << id;
        model.erase(id);
    }
    EXPECT_EQ(root.entries, 776u);
    EXPECT_EQ(leafChain(nodes, root.root), before);
    EXPECT_EQ(nodeCount(nodes.pages.at(before[1])), 0u);
    EXPECT_EQ(nodeNextOrLeftmost(nodes.pages.at(before[0])), before[1]);
    EXPECT_EQ(nodeNextOrLeftmost(nodes.pages.at(before[1])), before[2]);

    auto again = tree.erase(nodes, root, usersKey(300));
    ASSERT_TRUE(again.ok()) << again.status().message();
    EXPECT_FALSE(again.value());
    EXPECT_EQ(root.entries, 776u);

    for (std::uint64_t id = 0; id <= 1000; ++id) {
        expectFind(tree, nodes, root, model, id);
    }
    const Scanned fromGap = scanAll(tree, nodes, root, usersKey(224), 3);
    ASSERT_EQ(fromGap.size(), 3u);
    EXPECT_EQ(fromGap[0].first, usersKey(448));
    EXPECT_EQ(fromGap, modelFrom(model, 224, 3));
    EXPECT_EQ(scanAll(tree, nodes, root, usersKey(300)), modelFrom(model, 300));
    EXPECT_EQ(scanAll(tree, nodes, root, usersKey(0)), modelFrom(model, 0));
    expectVerifyOk(tree, nodes, root);
}

// M-001-S4-jjoa
TEST(BTree, M_001_S4_jjoa_bplx_bulkBuildOfNoKeysGivesOneEmptyLeaf) {
    const BTree tree(TreeKind::Users, 3);
    MemoryNodes nodes;
    TreeRoot root;
    const Status built = tree.bulkBuild(nodes, root, {}, {});
    ASSERT_TRUE(built.ok()) << built.message();
    ASSERT_EQ(nodes.pages.size(), 1u);
    EXPECT_EQ(root.height, 1u);
    EXPECT_EQ(root.entries, 0u);
    ASSERT_EQ(nodes.pages.count(root.root), 1u);
    const PageBytes& leaf = nodes.pages.at(root.root);
    EXPECT_EQ(pageType(leaf), PageType::IndexLeaf);
    EXPECT_EQ(nodeCount(leaf), 0u);
    EXPECT_EQ(nodeLevel(leaf), 0u);
    EXPECT_EQ(nodeNextOrLeftmost(leaf), 0u);

    auto found = tree.find(nodes, root, usersKey(5));
    ASSERT_TRUE(found.ok()) << found.status().message();
    EXPECT_FALSE(found.value().has_value());
    EXPECT_TRUE(scanAll(tree, nodes, root, usersKey(0)).empty());
    expectVerifyOk(tree, nodes, root);
}

// M-001-S4-jjoa
TEST(BTree, M_001_S4_jjoa_bplx_bulkBuildOfSortedKeysFindsLikeSingleInserts) {
    // Users: ids 0, 3, ..., 2997.
    {
        const BTree tree(TreeKind::Users, 3);
        std::vector<IndexKey> keys;
        std::vector<std::byte> values;
        UsersModel model;
        for (std::uint64_t i = 0; i < 1000; ++i) {
            const std::uint64_t id = i * 3;
            keys.push_back(usersKey(id));
            const IndexValue value = usersValue(id);
            values.insert(values.end(), value.begin(), value.end());
            model.emplace(id, value);
        }
        MemoryNodes bulkNodes;
        TreeRoot bulkRoot;
        const Status built = tree.bulkBuild(bulkNodes, bulkRoot, keys, values);
        ASSERT_TRUE(built.ok()) << built.message();
        EXPECT_EQ(bulkRoot.entries, 1000u);

        MemoryNodes insertNodes;
        TreeRoot insertRoot;
        ASSERT_TRUE(tree.initEmpty(insertNodes, insertRoot).ok());
        for (const auto& [id, value] : model) {
            ASSERT_TRUE(tree.insert(insertNodes, insertRoot, usersKey(id), value).ok());
        }

        for (std::uint64_t id = 0; id <= 3000; ++id) {
            auto bulk = tree.find(bulkNodes, bulkRoot, usersKey(id));
            auto single = tree.find(insertNodes, insertRoot, usersKey(id));
            ASSERT_TRUE(bulk.ok()) << bulk.status().message();
            ASSERT_TRUE(single.ok()) << single.status().message();
            EXPECT_EQ(bulk.value(), single.value()) << "id " << id;
            expectFind(tree, bulkNodes, bulkRoot, model, id);
        }
        EXPECT_EQ(scanAll(tree, bulkNodes, bulkRoot, usersKey(0)), modelFrom(model, 0));
        expectVerifyOk(tree, bulkNodes, bulkRoot);
    }
    // Friends: pairs (a, b) for a, b in 0..39, no value bytes.
    {
        const BTree tree(TreeKind::Friends, 3);
        std::vector<IndexKey> keys;
        for (std::uint64_t a = 0; a < 40; ++a) {
            for (std::uint64_t b = 0; b < 40; ++b) {
                keys.push_back(IndexKey{a, b * 2});
            }
        }
        MemoryNodes bulkNodes;
        TreeRoot bulkRoot;
        const Status built = tree.bulkBuild(bulkNodes, bulkRoot, keys, {});
        ASSERT_TRUE(built.ok()) << built.message();
        EXPECT_EQ(bulkRoot.entries, 1600u);

        MemoryNodes insertNodes;
        TreeRoot insertRoot;
        ASSERT_TRUE(tree.initEmpty(insertNodes, insertRoot).ok());
        for (const IndexKey& key : keys) {
            ASSERT_TRUE(tree.insert(insertNodes, insertRoot, key, {}).ok());
        }
        for (std::uint64_t a = 0; a <= 40; ++a) {
            for (std::uint64_t b = 0; b < 80; ++b) {
                const IndexKey key{a, b};
                auto bulk = tree.find(bulkNodes, bulkRoot, key);
                auto single = tree.find(insertNodes, insertRoot, key);
                ASSERT_TRUE(bulk.ok()) << bulk.status().message();
                ASSERT_TRUE(single.ok()) << single.status().message();
                EXPECT_EQ(bulk.value(), single.value()) << a << "," << b;
                const bool present = a < 40 && b % 2 == 0;
                EXPECT_EQ(bulk.value().has_value(), present) << a << "," << b;
                if (present) {
                    EXPECT_TRUE(bulk.value()->empty());
                }
            }
        }
        expectVerifyOk(tree, bulkNodes, bulkRoot);
    }
}

// M-001-S7-jjoa
TEST(BTree, M_001_S7_jjoa_bplx_fullPathAtMaxHeightAndDuplicateKeyAreRefusedUnchanged) {
    // A full leaf-to-root path at maxHeight 2: ascending inserts until refused.
    {
        const BTree tree(TreeKind::Users, 2);
        MemoryNodes nodes;
        TreeRoot root;
        ASSERT_TRUE(tree.initEmpty(nodes, root).ok());
        std::uint64_t next = 0;
        Status refused = Status::okStatus();
        for (; next < 70000; ++next) {
            nodes.resetCounts();
            refused = insertUser(tree, nodes, root, next);
            if (!refused.ok()) {
                break;
            }
        }
        ASSERT_FALSE(refused.ok()) << "70000 ascending inserts were all accepted at maxHeight 2";
        EXPECT_EQ(refused.code(), StatusCode::InvalidArgument) << refused.message();
        EXPECT_NE(refused.message().find("index is full at height 2"), std::string::npos)
            << refused.message();
        EXPECT_TRUE(nodes.modified.empty());
        EXPECT_TRUE(nodes.created.empty());
        EXPECT_EQ(root.height, 2u);
        EXPECT_EQ(root.entries, next);
        for (PageId leaf : leafChain(nodes, root.root)) {
            EXPECT_EQ(nodeCount(nodes.pages.at(leaf)), kUsersLeafCapacity) << "leaf " << leaf;
        }

        const auto snapshot = nodes.pages;
        const TreeRoot rootBefore = root;
        nodes.resetCounts();
        const Status again = insertUser(tree, nodes, root, next);
        EXPECT_EQ(again.code(), StatusCode::InvalidArgument) << again.message();
        EXPECT_TRUE(nodes.pages == snapshot);
        EXPECT_TRUE(nodes.modified.empty());
        EXPECT_TRUE(nodes.created.empty());
        EXPECT_EQ(root.root, rootBefore.root);
        EXPECT_EQ(root.height, rootBefore.height);
        EXPECT_EQ(root.entries, rootBefore.entries);
        auto found = tree.find(nodes, root, usersKey(next));
        ASSERT_TRUE(found.ok()) << found.status().message();
        EXPECT_FALSE(found.value().has_value());
        expectVerifyOk(tree, nodes, root);
    }
    // A key already present.
    {
        const BTree tree(TreeKind::Users, 3);
        MemoryNodes nodes;
        TreeRoot root;
        UsersModel model;
        buildAscending(tree, nodes, root, model, 0, 299);
        const auto snapshot = nodes.pages;
        const TreeRoot rootBefore = root;
        nodes.resetCounts();
        const IndexValue other = usersValue(999);
        const Status duplicate = tree.insert(nodes, root, usersKey(150), other);
        EXPECT_EQ(duplicate.code(), StatusCode::InvalidArgument) << duplicate.message();
        EXPECT_TRUE(nodes.pages == snapshot);
        EXPECT_TRUE(nodes.modified.empty());
        EXPECT_TRUE(nodes.created.empty());
        EXPECT_EQ(root.root, rootBefore.root);
        EXPECT_EQ(root.height, rootBefore.height);
        EXPECT_EQ(root.entries, 300u);
        expectFind(tree, nodes, root, model, 150);
    }
}

// M-001-S8-jjoa
TEST(BTree, M_001_S8_jjoa_bplx_verifyReportsCorruptionNamingThePage) {
    const BTree tree(TreeKind::Users, 3);
    MemoryNodes base;
    TreeRoot root;
    UsersModel model;
    buildAscending(tree, base, root, model, 0, 999);
    ASSERT_EQ(root.height, 2u);
    const std::vector<PageId> leaves = leafChain(base, root.root);
    ASSERT_EQ(leaves.size(), 5u);
    ASSERT_EQ(leafKeyAt(base.pages.at(leaves[2]), 0), 448u);
    expectVerifyOk(tree, base, root);

    // Unsorted leaf: the first two keys of the second leaf swapped.
    {
        MemoryNodes nodes = base;
        PageBytes& leaf = nodes.pages.at(leaves[1]);
        setLeafKeyAt(leaf, 0, 225);
        setLeafKeyAt(leaf, 1, 224);
        const Status verified = tree.verify(nodes, root);
        EXPECT_EQ(verified.code(), StatusCode::Corruption) << verified.message();
        EXPECT_TRUE(messageNamesOneOf(verified.message(), {leaves[1]})) << verified.message();
    }
    // A next-leaf link that skips the second leaf.
    {
        MemoryNodes nodes = base;
        putU64(nodes.pages.at(leaves[0]), 40, leaves[2]);
        const Status verified = tree.verify(nodes, root);
        EXPECT_EQ(verified.code(), StatusCode::Corruption) << verified.message();
        EXPECT_TRUE(messageNamesOneOf(verified.message(), {leaves[0], leaves[1]}))
            << verified.message();
    }
    // A next-leaf link from the last leaf back to the first.
    {
        MemoryNodes nodes = base;
        putU64(nodes.pages.at(leaves[4]), 40, leaves[0]);
        const Status verified = tree.verify(nodes, root);
        EXPECT_EQ(verified.code(), StatusCode::Corruption) << verified.message();
        EXPECT_TRUE(messageNamesOneOf(verified.message(), {leaves[4], leaves[0]}))
            << verified.message();
    }
    // The third leaf's first key 448 lowered to 300, below its separator 448.
    {
        MemoryNodes nodes = base;
        setLeafKeyAt(nodes.pages.at(leaves[2]), 0, 300);
        const Status verified = tree.verify(nodes, root);
        EXPECT_EQ(verified.code(), StatusCode::Corruption) << verified.message();
        EXPECT_TRUE(messageNamesOneOf(verified.message(), {leaves[2], root.root}))
            << verified.message();
    }
    // TreeRoot claims 999 entries; the tree holds 1000.
    {
        MemoryNodes nodes = base;
        TreeRoot wrong = root;
        wrong.entries = 999;
        const Status verified = tree.verify(nodes, wrong);
        EXPECT_EQ(verified.code(), StatusCode::Corruption) << verified.message();
        EXPECT_TRUE(messageNamesOneOf(verified.message(), {root.root})) << verified.message();
    }
}

void expectTreeEqualsModel(const BTree& tree, MemoryNodes& nodes, const TreeRoot& root,
                           const UsersModel& model, std::uint64_t probeLimit) {
    EXPECT_EQ(root.entries, model.size());
    for (std::uint64_t id = 0; id < probeLimit; ++id) {
        expectFind(tree, nodes, root, model, id);
    }
    EXPECT_EQ(scanAll(tree, nodes, root, usersKey(0)), modelFrom(model, 0));
    for (std::uint64_t from = 0; from < probeLimit; from += probeLimit / 40 + 1) {
        EXPECT_EQ(scanAll(tree, nodes, root, usersKey(from), 300), modelFrom(model, from, 300))
            << "from " << from;
    }
    expectVerifyOk(tree, nodes, root);
}

// M-001-S10-jjoa
TEST(BTree, M_001_S10_jjoa_bplx_fullHeightTwoRootSplitsAscending) {
    const BTree tree(TreeKind::Users, 3);
    MemoryNodes nodes;
    TreeRoot root;
    ASSERT_TRUE(tree.initEmpty(nodes, root).ok());
    UsersModel model;
    std::uint64_t id = 0;
    bool reachedTwo = false;
    for (; id < 100000 && root.height < 3; ++id) {
        reachedTwo = reachedTwo || root.height == 2;
        const Status inserted = insertUser(tree, nodes, root, id);
        ASSERT_TRUE(inserted.ok()) << "id " << id << ": " << inserted.message();
        model.emplace(id, usersValue(id));
    }
    ASSERT_TRUE(reachedTwo);
    ASSERT_EQ(root.height, 3u) << "no root split within 100000 ascending inserts";
    EXPECT_EQ(nodeLevel(nodes.pages.at(root.root)), 2u);
    expectVerifyOk(tree, nodes, root);
    for (std::uint64_t more = 0; more < 300; ++more, ++id) {
        ASSERT_TRUE(insertUser(tree, nodes, root, id).ok()) << "id " << id;
        model.emplace(id, usersValue(id));
    }
    EXPECT_EQ(root.height, 3u);
    expectTreeEqualsModel(tree, nodes, root, model, id + 10);
}

// M-001-S10-jjoa
TEST(BTree, M_001_S10_jjoa_bplx_fullHeightTwoRootSplitsSeededRandom) {
    const BTree tree(TreeKind::Users, 3);
    MemoryNodes nodes;
    TreeRoot root;
    ASSERT_TRUE(tree.initEmpty(nodes, root).ok());
    std::vector<std::uint64_t> order(300000);
    std::iota(order.begin(), order.end(), std::uint64_t{0});
    std::mt19937 rng(20261225);
    std::shuffle(order.begin(), order.end(), rng);

    UsersModel model;
    std::size_t next = 0;
    bool reachedTwo = false;
    for (; next < order.size() && root.height < 3; ++next) {
        reachedTwo = reachedTwo || root.height == 2;
        const Status inserted = insertUser(tree, nodes, root, order[next]);
        ASSERT_TRUE(inserted.ok()) << "id " << order[next] << ": " << inserted.message();
        model.emplace(order[next], usersValue(order[next]));
    }
    ASSERT_TRUE(reachedTwo);
    ASSERT_EQ(root.height, 3u) << "no root split within 300000 random inserts";
    EXPECT_EQ(nodeLevel(nodes.pages.at(root.root)), 2u);
    expectVerifyOk(tree, nodes, root);
    for (std::size_t more = 0; more < 300 && next < order.size(); ++more, ++next) {
        ASSERT_TRUE(insertUser(tree, nodes, root, order[next]).ok()) << "id " << order[next];
        model.emplace(order[next], usersValue(order[next]));
    }
    EXPECT_EQ(root.height, 3u);
    expectTreeEqualsModel(tree, nodes, root, model, 300000);
}

}  // namespace
