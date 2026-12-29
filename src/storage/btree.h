#ifndef GRAPHSTORE_STORAGE_BTREE_H
#define GRAPHSTORE_STORAGE_BTREE_H

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "storage/page.h"
#include "storage/status.h"

namespace graphstore::storage {

// A key of either tree. The users tree uses (user id, 0); the friendships
// tree uses (user id, friend id), so the friends of one user are one key
// range and friendsOf is a range scan.
struct IndexKey {
    std::uint64_t hi = 0;
    std::uint64_t lo = 0;

    auto operator<=>(const IndexKey&) const = default;
};

enum class TreeKind : std::uint16_t {
    Users = 1,
    Friends = 2,
};

// A design default, not a measured optimum. With the root never split at
// this height an insert changes at most 2 * 4 - 1 = 7 pages, and a split that
// grows a tree from height 3 changes 2 * 3 + 1 = 7, so two inserts plus the
// index meta page fit the 16 index images of one log record.
inline constexpr std::uint16_t kMaxIndexHeight = 4;

// Node layout after the page header (all integers little-endian):
//   [32,34) entry count u16
//   [34,36) tree kind u16 (TreeKind)
//   [36,38) level u16, 0 for a leaf
//   [38,40) reserved, zero
//   [40,48) leaf: next leaf page id, 0 for none
//           internal: leftmost child page id
//   [48,..) entries, fixed width, ascending by key
// A leaf entry is the key then the value; an internal entry is a separator
// key then the page id of the child on its right. A separator is the first
// key of its right subtree, so key k goes to the rightmost child whose
// separator is <= k, and to the leftmost child when none is. Fixed-width
// entries make every node binary-searchable with no slot directory.
inline constexpr std::size_t kNodeCountOffset = kPageHeaderSize;
inline constexpr std::size_t kNodeKindOffset = kPageHeaderSize + 2;
inline constexpr std::size_t kNodeLevelOffset = kPageHeaderSize + 4;
inline constexpr std::size_t kNodeLinkOffset = kPageHeaderSize + 8;
inline constexpr std::size_t kNodeEntriesOffset = 48;

// post: "users" or "friendships", the tree's name in error messages
std::string kindName(TreeKind kind);
// post: 8 for Users, 16 for Friends
std::size_t keyWidth(TreeKind kind);
// post: 10 for Users (page u64 + slot u16), 0 for Friends. Friendship keys
//       carry no value (a covering index), because friendship records move
//       (first-friend-page relocation, swap-remove) and a tree of record
//       locations would need one leaf image per moved record.
std::size_t valueWidth(TreeKind kind);
// post: entries that fit one leaf: 224 for Users, 253 for Friends
std::size_t leafCapacity(TreeKind kind);
// post: separators that fit one internal node: 253 for Users, 168 for Friends
std::size_t internalCapacity(TreeKind kind);
// post: the height BTree::bulkBuild gives a tree of keys entries, 1 for none
std::uint16_t bulkBuildHeight(TreeKind kind, std::size_t keys);

// Where a tree lives: its root page, its number of levels (1 for a lone
// leaf) and the number of keys it holds.
struct TreeRoot {
    PageId root = 0;
    std::uint16_t height = 0;
    std::uint64_t entries = 0;

    bool operator==(const TreeRoot&) const = default;
};

// The value bytes of one key, valueWidth(kind) long.
using IndexValue = std::vector<std::byte>;

// How the tree reaches its pages, so the same code runs over an in-memory
// page map in tests, over a mutation's scratch pages in the durable store and
// over a buffer pool for lookups and bulk builds. A span returned by modify or
// create stays valid only until the next call on the access.
class NodeAccess {
public:
    NodeAccess() = default;
    NodeAccess(const NodeAccess&) = default;
    NodeAccess& operator=(const NodeAccess&) = default;
    virtual ~NodeAccess() = default;

    // post: out holds a copy of page id; during a mutation the scratch copy
    //       when the mutation already changed that page
    virtual Status read(PageId id, PageSpan out) = 0;

    // post: a read-only span of page id, valid until the next view or read
    //       call on this access or its destruction; the default reads into
    //       scratch through read and returns scratch, or read's error
    //       unchanged. Lookups only search a node, so an access over cached
    //       pages may hand out those bytes in place instead of a copy.
    virtual Result<ConstPageSpan> view(PageId id, PageSpan scratch);

    // post: the writable copy of page id, the same one when id is modified
    //       again within one mutation
    virtual Result<PageSpan> modify(PageId id) = 0;

    // post: a fresh zero-filled page of type with its id in its header
    virtual Result<PageSpan> create(PageType type) = 0;
};

// post: return true to continue the scan, false to stop it
using ScanCallback = std::function<bool(IndexKey key, std::span<const std::byte> value)>;

// One B+ tree of index pages: sibling-linked leaves, no global state. A full
// node splits in half, except a full rightmost node of its level receiving a
// key above all its keys (append split): it stays full, and the sibling it
// allocates takes only that key (a leaf) or only the inserted child, with the
// key moved up (an internal node). User ids are appended in order, and a half
// split would leave every users leaf half full forever. Erase removes a key
// from its leaf only and never merges, borrows or frees a node; an emptied leaf stays
// linked and lookups stay correct.
class BTree {
public:
    // pre: 1 <= maxHeight
    BTree(TreeKind kind, std::uint16_t maxHeight);

    // post: root is one empty leaf created through nodes, height 1, entries 0
    Status initEmpty(NodeAccess& nodes, TreeRoot& root) const;

    // pre: value.size() == valueWidth(kind)
    // post: the key is in the tree and root.entries grew by one. InvalidArgument
    //       before any modify or create when the key is already present, when
    //       root.height exceeds maxHeight, or when root.height equals
    //       maxHeight and every node on the leaf-to-root path is full
    //       ("<kind> index is full at height <h>"), so a refused insert changes
    //       no node byte
    Status insert(NodeAccess& nodes, TreeRoot& root, IndexKey key,
                  std::span<const std::byte> value) const;

    // post: true and root.entries shrank by one when the key was present and
    //       is removed from its leaf, false with nothing changed when it was not
    Result<bool> erase(NodeAccess& nodes, TreeRoot& root, IndexKey key) const;

    // post: the key's value bytes, or nothing
    Result<std::optional<IndexValue>> find(NodeAccess& nodes, const TreeRoot& root,
                                           IndexKey key) const;

    // post: callback gets every key >= from in ascending order, following
    //       next-leaf links, until it returns false or the keys run out;
    //       Corruption when a next-leaf link returns to a leaf already visited
    Status scanFrom(NodeAccess& nodes, const TreeRoot& root, IndexKey from,
                    const ScanCallback& callback) const;

    // pre: keys strictly ascending; values holds keys.size() * valueWidth(kind)
    //      bytes, entry i at i * valueWidth(kind)
    // post: leaves filled to capacity left to right and linked, each level above
    //       built from the first key and page id of each child until one root;
    //       0 keys gives initEmpty. InvalidArgument for unsorted keys, a values
    //       size mismatch or a tree taller than maxHeight
    Status bulkBuild(NodeAccess& nodes, TreeRoot& root, std::span<const IndexKey> keys,
                     std::span<const std::byte> values) const;

    // post: Ok when every node has the expected kind, page type and level,
    //       strictly ascending keys within its separator bounds and a count
    //       within capacity, every leaf is reached once through the next-leaf
    //       links in key order and the key total equals root.entries; else
    //       Corruption "<page>: <what>" for the first violation
    Status verify(NodeAccess& nodes, const TreeRoot& root) const;

    // post: how many more entries the root holds before it must split
    Result<std::uint16_t> freeRootEntries(NodeAccess& nodes, const TreeRoot& root) const;

private:
    TreeKind kind_;
    std::uint16_t maxHeight_;
};

// post: "index page <n> (page id <id>)" for a flagged id, "page <id>" otherwise
std::string nodeName(PageId id);

}  // namespace graphstore::storage

#endif
