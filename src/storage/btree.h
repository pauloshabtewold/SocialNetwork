#ifndef GRAPHSTORE_STORAGE_BTREE_H
#define GRAPHSTORE_STORAGE_BTREE_H

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "storage/page.h"
#include "storage/status.h"

namespace graphstore::storage {

// A B+ tree key. The users tree uses (id, 0).
struct IndexKey {
    std::uint64_t hi = 0;
    std::uint64_t lo = 0;
    auto operator<=>(const IndexKey&) const = default;
};

enum class TreeKind : std::uint16_t {
    Users = 1,
    Friends = 2,
};

// Node layout after the page header:
//   [32,34) entry count
//   [34,36) kind
//   [36,38) level, 0 for a leaf
//   [38,40) reserved, zero
//   [40,48) next leaf id (0 none) in a leaf, leftmost child in an internal node
//   entries from kNodeEntriesOffset
inline constexpr std::size_t kNodeEntriesOffset = 48;

// post: 8 for Users, 16 for Friends
std::size_t keyWidth(TreeKind kind);
// post: 10 (page u64 + slot u16) for Users, 0 for Friends
std::size_t valueWidth(TreeKind kind);
// post: (kPageSize - kNodeEntriesOffset) / entry width of a leaf entry
std::size_t leafCapacity(TreeKind kind);
// post: (kPageSize - kNodeEntriesOffset) / entry width of an internal entry
std::size_t internalCapacity(TreeKind kind);

struct TreeRoot {
    PageId root = 0;
    std::uint16_t height = 0;
    std::uint64_t entries = 0;
};

using IndexValue = std::vector<std::byte>;

// Page storage the tree reads and changes nodes through.
class NodeAccess {
public:
    virtual ~NodeAccess() = default;
    // post: out holds a copy of node id; during a mutation the scratch copy
    //       when one exists
    virtual Status read(PageId id, PageSpan out) = 0;
    // post: the writable copy of node id, the same one when touched again
    virtual Result<PageSpan> modify(PageId id) = 0;
    // post: a fresh index page of the given type, its header holding its id
    virtual Result<PageSpan> create(PageType type) = 0;
};

// post: return true to continue the scan, false to stop it
using ScanCallback = std::function<bool(IndexKey key, std::span<const std::byte> value)>;

class BTree {
public:
    BTree(TreeKind kind, std::uint16_t maxHeight);

    // post: root names one empty leaf, height 1, entries 0
    Status initEmpty(NodeAccess& nodes, TreeRoot& root) const;

    // pre: key absent (present: InvalidArgument, nothing changed);
    //      value.size() == valueWidth(kind)
    // post: at maxHeight with the leaf-to-root path all full: InvalidArgument
    //       "<kind> index is full at height <h>" before any modify
    Status insert(NodeAccess& nodes, TreeRoot& root, IndexKey key,
                  std::span<const std::byte> value) const;

    // post: true when key was present and is removed from its leaf
    Result<bool> erase(NodeAccess& nodes, TreeRoot& root, IndexKey key) const;

    Result<std::optional<IndexValue>> find(NodeAccess& nodes, const TreeRoot& root,
                                           IndexKey key) const;

    // post: callback gets every key >= from in ascending order until it
    //       returns false
    Status scanFrom(NodeAccess& nodes, const TreeRoot& root, IndexKey from,
                    const ScanCallback& callback) const;

    // pre: keys strictly ascending; values.size() == keys.size() * valueWidth(kind)
    // post: 0 keys gives initEmpty
    Status bulkBuild(NodeAccess& nodes, TreeRoot& root, std::span<const IndexKey> keys,
                     std::span<const std::byte> values) const;

    // post: Ok, or the first violation as Corruption "<page>: <what>"
    Status verify(NodeAccess& nodes, const TreeRoot& root) const;

    std::uint16_t freeRootEntries(NodeAccess& nodes, const TreeRoot& root) const;

private:
    [[maybe_unused]] TreeKind kind_;
    [[maybe_unused]] std::uint16_t maxHeight_;
};

}  // namespace graphstore::storage

#endif
