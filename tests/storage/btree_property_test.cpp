#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <map>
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
using graphstore::storage::IndexKey;
using graphstore::storage::IndexValue;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::TreeKind;
using graphstore::storage::TreeRoot;
using graphstore::test::btree::MemoryNodes;
using graphstore::test::btree::usersValue;

using Model = std::map<IndexKey, IndexValue>;
using Scanned = std::vector<std::pair<IndexKey, IndexValue>>;

constexpr int kSeeds = 200;
constexpr int kStepsPerSequence = 800;

IndexKey randomKey(TreeKind kind, std::mt19937& rng) {
    if (kind == TreeKind::Users) {
        return IndexKey{std::uniform_int_distribution<std::uint64_t>(0, 1999)(rng), 0};
    }
    std::uniform_int_distribution<std::uint64_t> part(0, 49);
    const std::uint64_t hi = part(rng);
    return IndexKey{hi, part(rng)};
}

IndexValue valueFor(TreeKind kind, IndexKey key) {
    return kind == TreeKind::Users ? usersValue(key.hi) : IndexValue{};
}

// post: an empty string when the tree answers find for probe and a scanFrom
//       of limit entries from start exactly as the model does and verify is
//       Ok, else what differed
std::string compareWithModel(const BTree& tree, MemoryNodes& nodes, const TreeRoot& root,
                             const Model& model, IndexKey probe, IndexKey start,
                             std::size_t limit) {
    auto found = tree.find(nodes, root, probe);
    if (!found.ok()) {
        return "find failed: " + found.status().message();
    }
    auto it = model.find(probe);
    if (it == model.end() ? found.value().has_value()
                          : (!found.value().has_value() || *found.value() != it->second)) {
        return "find differs for key (" + std::to_string(probe.hi) + "," +
               std::to_string(probe.lo) + ")";
    }

    Scanned scanned;
    const Status scan =
        tree.scanFrom(nodes, root, start, [&](IndexKey key, std::span<const std::byte> value) {
            scanned.emplace_back(key, IndexValue(value.begin(), value.end()));
            return scanned.size() < limit;
        });
    if (!scan.ok()) {
        return "scanFrom failed: " + scan.message();
    }
    Scanned expected;
    for (auto m = model.lower_bound(start); m != model.end() && expected.size() < limit; ++m) {
        expected.emplace_back(m->first, m->second);
    }
    if (scanned != expected) {
        return "scanFrom differs from (" + std::to_string(start.hi) + "," +
               std::to_string(start.lo) + "): " + std::to_string(scanned.size()) + " vs " +
               std::to_string(expected.size()) + " entries";
    }
    if (root.entries != model.size()) {
        return "entries " + std::to_string(root.entries) + " vs model " +
               std::to_string(model.size());
    }
    const Status verified = tree.verify(nodes, root);
    if (!verified.ok()) {
        return "verify: " + verified.message();
    }
    return "";
}

void runSequence(TreeKind kind, std::uint16_t maxHeight, std::uint32_t seed) {
    const BTree tree(kind, maxHeight);
    MemoryNodes nodes;
    TreeRoot root;
    const Status init = tree.initEmpty(nodes, root);
    ASSERT_TRUE(init.ok()) << init.message();
    Model model;
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> percent(0, 99);
    std::uniform_int_distribution<std::size_t> limitDist(1, 400);

    for (int step = 0; step < kStepsPerSequence; ++step) {
        const IndexKey key = randomKey(kind, rng);
        const bool doInsert = percent(rng) < 75;
        if (doInsert) {
            const IndexValue value = valueFor(kind, key);
            const Status inserted = tree.insert(nodes, root, key, value);
            const bool present = model.count(key) == 1;
            if (present) {
                ASSERT_EQ(inserted.code(), StatusCode::InvalidArgument)
                    << "seed " << seed << " step " << step << ": duplicate accepted";
            } else if (!inserted.ok()) {
                // Refused for maxHeight: the model skips it too.
                ASSERT_EQ(inserted.code(), StatusCode::InvalidArgument)
                    << "seed " << seed << " step " << step << ": " << inserted.message();
                ASSERT_NE(inserted.message().find("index is full"), std::string::npos)
                    << "seed " << seed << " step " << step << ": " << inserted.message();
                ASSERT_EQ(root.height, maxHeight) << "seed " << seed << " step " << step;
            } else {
                model.emplace(key, value);
            }
        } else {
            auto erased = tree.erase(nodes, root, key);
            ASSERT_TRUE(erased.ok()) << "seed " << seed << " step " << step << ": "
                                     << erased.status().message();
            ASSERT_EQ(erased.value(), model.erase(key) == 1) << "seed " << seed << " step " << step;
        }
        const IndexKey probe = percent(rng) < 50 ? key : randomKey(kind, rng);
        const IndexKey start = randomKey(kind, rng);
        const std::string diff =
            compareWithModel(tree, nodes, root, model, probe, start, limitDist(rng));
        ASSERT_EQ(diff, "") << "kind " << static_cast<int>(kind) << " maxHeight " << maxHeight
                            << " seed " << seed << " step " << step;
    }
    // The whole tree once more from the smallest key.
    const std::string diff =
        compareWithModel(tree, nodes, root, model, IndexKey{0, 0}, IndexKey{0, 0}, SIZE_MAX);
    ASSERT_EQ(diff, "") << "kind " << static_cast<int>(kind) << " maxHeight " << maxHeight
                        << " seed " << seed << " final";
}

// M-001-S1-jjoa
TEST(BTreeProperty, M_001_S1_jjoa_bplx_randomInsertEraseMatchesModelForBothKinds) {
    for (TreeKind kind : {TreeKind::Users, TreeKind::Friends}) {
        for (std::uint16_t maxHeight : {std::uint16_t{2}, std::uint16_t{3}, std::uint16_t{4}}) {
            for (int seed = 1; seed <= kSeeds; ++seed) {
                runSequence(kind, maxHeight, static_cast<std::uint32_t>(seed));
                if (HasFatalFailure()) {
                    return;
                }
            }
        }
    }
}

}  // namespace
