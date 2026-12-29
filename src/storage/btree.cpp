#include "storage/btree.h"

#include <algorithm>
#include <array>
#include <unordered_set>
#include <utility>

// The B+ tree operations of btree.h. Nodes are decoded into a Node for every
// change and read in place for lookups; every count is checked against the
// node capacity before an entry is read, so a damaged count never reads past
// the page.

namespace graphstore::storage {

namespace {

using PageBuffer = std::array<std::byte, kPageSize>;

// A decoded node. children[i] is the child to the right of keys[i]; the
// leftmost child of an internal node and the next leaf of a leaf are link.
struct Node {
    PageId id = 0;
    std::uint16_t level = 0;
    PageId link = 0;
    std::vector<IndexKey> keys;
    std::vector<std::byte> values;
    std::vector<PageId> children;
};

// One internal node or leaf on the path of a descent: the child taken (0 is
// the leftmost) and whether the node is the rightmost of its level.
struct PathStep {
    PageId id = 0;
    std::size_t child = 0;
    bool full = false;
    bool rightmost = false;
};

std::ptrdiff_t signedIndex(std::size_t index) {
    return static_cast<std::ptrdiff_t>(index);
}

std::size_t entryWidth(TreeKind kind, std::uint16_t level) {
    return keyWidth(kind) + (level == 0 ? valueWidth(kind) : 8);
}

std::size_t capacityAt(TreeKind kind, std::uint16_t level) {
    return level == 0 ? leafCapacity(kind) : internalCapacity(kind);
}

std::size_t entryOffset(TreeKind kind, std::uint16_t level, std::size_t index) {
    return kNodeEntriesOffset + index * entryWidth(kind, level);
}

PageType nodeType(std::uint16_t level) {
    return level == 0 ? PageType::IndexLeaf : PageType::IndexInternal;
}

std::string keyText(TreeKind kind, IndexKey key) {
    if (kind == TreeKind::Users) {
        return "user " + std::to_string(key.hi);
    }
    return "friendship " + std::to_string(key.hi) + "-" + std::to_string(key.lo);
}

Status corrupt(PageId id, const std::string& what) {
    return Status(StatusCode::Corruption, nodeName(id) + ": " + what);
}

IndexKey readKey(ConstPageSpan page, std::size_t offset, TreeKind kind) {
    IndexKey key;
    key.hi = getU64(page, offset);
    if (keyWidth(kind) == 16) {
        key.lo = getU64(page, offset + 8);
    }
    return key;
}

void writeKey(PageSpan page, std::size_t offset, TreeKind kind, IndexKey key) {
    putU64(page, offset, key.hi);
    if (keyWidth(kind) == 16) {
        putU64(page, offset + 8, key.lo);
    }
}

IndexKey keyAt(ConstPageSpan page, TreeKind kind, std::uint16_t level, std::size_t index) {
    return readKey(page, entryOffset(kind, level, index), kind);
}

PageId childAt(ConstPageSpan page, TreeKind kind, std::uint16_t level, std::size_t index) {
    return getU64(page, entryOffset(kind, level, index) + keyWidth(kind));
}

std::size_t nodeCount(ConstPageSpan page) {
    return getU16(page, kNodeCountOffset);
}

// post: Ok when page is a node of kind at level with id in its header and a
//       count within capacity
Status checkHeader(ConstPageSpan page, PageId id, TreeKind kind, std::uint16_t level) {
    if (pageId(page) != id) {
        return corrupt(id, "header holds page id " + std::to_string(pageId(page)));
    }
    if (pageType(page) != nodeType(level)) {
        return corrupt(id, "page type " +
                               std::to_string(static_cast<std::uint16_t>(pageType(page))) +
                               " where a level " + std::to_string(level) + " node belongs");
    }
    const std::uint16_t storedKind = getU16(page, kNodeKindOffset);
    if (storedKind != static_cast<std::uint16_t>(kind)) {
        return corrupt(id, "tree kind " + std::to_string(storedKind) + " in the " +
                               kindName(kind) + " index");
    }
    const std::uint16_t storedLevel = getU16(page, kNodeLevelOffset);
    if (storedLevel != level) {
        return corrupt(id, "level " + std::to_string(storedLevel) + " where level " +
                               std::to_string(level) + " belongs");
    }
    if (nodeCount(page) > capacityAt(kind, level)) {
        return corrupt(id, std::to_string(nodeCount(page)) + " entries exceed the capacity " +
                               std::to_string(capacityAt(kind, level)));
    }
    return Status::okStatus();
}

// post: page holds node id read through access and checked as a node at level
Status readNode(NodeAccess& access, PageId id, TreeKind kind, std::uint16_t level,
                PageBuffer& page) {
    const Status status = access.read(id, page);
    if (!status.ok()) {
        return status;
    }
    return checkHeader(page, id, kind, level);
}

// post: node id seen through access.view and checked as a node at level;
//       scratch is only written when the access copies
Result<ConstPageSpan> viewNode(NodeAccess& access, PageId id, TreeKind kind,
                               std::uint16_t level, PageBuffer& scratch) {
    Result<ConstPageSpan> page = access.view(id, scratch);
    if (!page.ok()) {
        return page.status();
    }
    const Status header = checkHeader(page.value(), id, kind, level);
    if (!header.ok()) {
        return header;
    }
    return page;
}

// pre: checkHeader(page, id, kind, level) is Ok
Node decodeNode(ConstPageSpan page, PageId id, TreeKind kind, std::uint16_t level) {
    Node node;
    node.id = id;
    node.level = level;
    node.link = getU64(page, kNodeLinkOffset);
    const std::size_t count = nodeCount(page);
    const std::size_t width = valueWidth(kind);
    // One entry more than count, because a change inserts before it encodes.
    node.keys.reserve(count + 1);
    if (level == 0) {
        node.values.reserve((count + 1) * width);
    } else {
        node.children.reserve(count + 1);
    }
    for (std::size_t i = 0; i < count; ++i) {
        node.keys.push_back(keyAt(page, kind, level, i));
        const std::size_t after = entryOffset(kind, level, i) + keyWidth(kind);
        if (level == 0) {
            const auto value = page.subspan(after, width);
            node.values.insert(node.values.end(), value.begin(), value.end());
        } else {
            node.children.push_back(getU64(page, after));
        }
    }
    return node;
}

// post: the node's fields and entries are in page; every byte after the
//       entries is zero, so equal nodes give equal pages
void encodeNode(PageSpan page, const Node& node, TreeKind kind) {
    std::fill(page.begin() + kPageHeaderSize, page.end(), std::byte{0});
    setPageType(page, nodeType(node.level));
    putU16(page, kNodeCountOffset, static_cast<std::uint16_t>(node.keys.size()));
    putU16(page, kNodeKindOffset, static_cast<std::uint16_t>(kind));
    putU16(page, kNodeLevelOffset, node.level);
    putU64(page, kNodeLinkOffset, node.link);
    const std::size_t width = valueWidth(kind);
    for (std::size_t i = 0; i < node.keys.size(); ++i) {
        const std::size_t offset = entryOffset(kind, node.level, i);
        writeKey(page, offset, kind, node.keys[i]);
        const std::size_t after = offset + keyWidth(kind);
        if (node.level == 0) {
            std::copy_n(node.values.begin() + signedIndex(i * width), width,
                        page.begin() + signedIndex(after));
        } else {
            putU64(page, after, node.children[i]);
        }
    }
}

// post: the first entry whose key is not below key (count when none is)
std::size_t lowerBound(ConstPageSpan page, TreeKind kind, std::uint16_t level, IndexKey key) {
    std::size_t low = 0;
    std::size_t high = nodeCount(page);
    while (low < high) {
        const std::size_t mid = low + (high - low) / 2;
        if (keyAt(page, kind, level, mid) < key) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    return low;
}

// post: the child index (0 is the leftmost) whose subtree holds key: one past
//       the rightmost separator <= key
std::size_t childIndexFor(ConstPageSpan page, TreeKind kind, std::uint16_t level, IndexKey key) {
    std::size_t low = 0;
    std::size_t high = nodeCount(page);
    while (low < high) {
        const std::size_t mid = low + (high - low) / 2;
        if (keyAt(page, kind, level, mid) <= key) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    return low;
}

PageId childPage(ConstPageSpan page, TreeKind kind, std::uint16_t level, std::size_t index) {
    return index == 0 ? getU64(page, kNodeLinkOffset) : childAt(page, kind, level, index - 1);
}

// post: true when the leaf in page holds key at pos
bool leafHolds(ConstPageSpan page, TreeKind kind, std::size_t pos, IndexKey key) {
    return pos < nodeCount(page) && keyAt(page, kind, 0, pos) == key;
}

Status checkRootHeight(TreeKind kind, const TreeRoot& root, std::uint16_t maxHeight) {
    if (root.height == 0 || root.height > maxHeight) {
        return corrupt(root.root, "the " + kindName(kind) + " index has height " +
                                      std::to_string(root.height) + ", outside 1 to " +
                                      std::to_string(maxHeight));
    }
    return Status::okStatus();
}

// post: the leaf whose key range holds key, seen through access.view, and its
//       id in leafId; the span is valid until the next view or read on
//       access. Corruption for a root height outside 1 to maxHeight
Result<ConstPageSpan> descendToLeaf(NodeAccess& access, TreeKind kind, const TreeRoot& root,
                                    std::uint16_t maxHeight, IndexKey key, PageBuffer& scratch,
                                    PageId& leafId) {
    const Status height = checkRootHeight(kind, root, maxHeight);
    if (!height.ok()) {
        return height;
    }
    PageId id = root.root;
    for (auto level = static_cast<std::uint16_t>(root.height - 1); level > 0; --level) {
        const Result<ConstPageSpan> page = viewNode(access, id, kind, level, scratch);
        if (!page.ok()) {
            return page.status();
        }
        id = childPage(page.value(), kind, level, childIndexFor(page.value(), kind, level, key));
    }
    Result<ConstPageSpan> leaf = viewNode(access, id, kind, 0, scratch);
    if (leaf.ok()) {
        leafId = id;
    }
    return leaf;
}

// Remembers the leaves a scan has visited: inline for the first
// kInlineLeaves, which covers a friendsOf scan of one or two leaves with no
// allocation, and in a hash set past that, so a long scan stays bounded by
// the number of distinct leaves.
class VisitedLeaves {
public:
    explicit VisitedLeaves(PageId first) { insert(first); }

    // post: true when id was not visited before; it is visited now
    bool insert(PageId id) {
        if (!overflow_.empty()) {
            return overflow_.insert(id).second;
        }
        if (std::find(inline_.begin(), inline_.begin() + signedIndex(count_), id) !=
            inline_.begin() + signedIndex(count_)) {
            return false;
        }
        if (count_ < inline_.size()) {
            inline_[count_++] = id;
            return true;
        }
        overflow_.insert(inline_.begin(), inline_.end());
        return overflow_.insert(id).second;
    }

private:
    static constexpr std::size_t kInlineLeaves = 8;
    std::array<PageId, kInlineLeaves> inline_{};
    std::size_t count_ = 0;
    std::unordered_set<PageId> overflow_;
};

Result<Node> loadForChange(NodeAccess& access, PageId id, TreeKind kind, std::uint16_t level) {
    Result<PageSpan> page = access.modify(id);
    if (!page.ok()) {
        return page.status();
    }
    const Status header = checkHeader(page.value(), id, kind, level);
    if (!header.ok()) {
        return header;
    }
    return decodeNode(page.value(), id, kind, level);
}

Status storeNode(NodeAccess& access, const Node& node, TreeKind kind) {
    Result<PageSpan> page = access.modify(node.id);
    if (!page.ok()) {
        return page.status();
    }
    encodeNode(page.value(), node, kind);
    return Status::okStatus();
}

// post: a fresh page holds node, and node.id is its page id
Status createNode(NodeAccess& access, Node& node, TreeKind kind) {
    Result<PageSpan> page = access.create(nodeType(node.level));
    if (!page.ok()) {
        return page.status();
    }
    node.id = pageId(page.value());
    encodeNode(page.value(), node, kind);
    return Status::okStatus();
}

template <typename T>
std::vector<T> takeTail(std::vector<T>& items, std::size_t from) {
    std::vector<T> tail(items.begin() + signedIndex(from), items.end());
    items.resize(from);
    return tail;
}

// The key and new right sibling a split pushes into the parent.
struct Promotion {
    IndexKey key;
    PageId right = 0;
};

// pre: leaf holds capacity + 1 entries, the new one at inserted
// post: leaf and its new right sibling are stored and linked old -> new ->
//       old next
Result<Promotion> splitLeaf(NodeAccess& access, Node& leaf, TreeKind kind, std::size_t inserted,
                            bool rightmost) {
    const bool append = rightmost && inserted + 1 == leaf.keys.size();
    const std::size_t keep = append ? leaf.keys.size() - 1 : leaf.keys.size() / 2;
    Node right;
    right.level = 0;
    right.link = leaf.link;
    right.keys = takeTail(leaf.keys, keep);
    right.values = takeTail(leaf.values, keep * valueWidth(kind));
    Status status = createNode(access, right, kind);
    if (!status.ok()) {
        return status;
    }
    leaf.link = right.id;
    status = storeNode(access, leaf, kind);
    if (!status.ok()) {
        return status;
    }
    return Promotion{right.keys.front(), right.id};
}

// pre: node holds capacity + 1 separators, the new one at inserted
// post: node and its new right sibling are stored; the middle separator (the
//       inserted one for an append split) moves up, and its child becomes the
//       right sibling's leftmost child
Result<Promotion> splitInternal(NodeAccess& access, Node& node, TreeKind kind,
                                std::size_t inserted, bool rightmost) {
    const bool append = rightmost && inserted + 1 == node.keys.size();
    const std::size_t up = append ? node.keys.size() - 1 : node.keys.size() / 2;
    Node right;
    right.level = node.level;
    right.link = node.children[up];
    right.keys = takeTail(node.keys, up + 1);
    right.children = takeTail(node.children, up + 1);
    const IndexKey promoted = node.keys.back();
    node.keys.pop_back();
    node.children.pop_back();
    Status status = createNode(access, right, kind);
    if (!status.ok()) {
        return status;
    }
    status = storeNode(access, node, kind);
    if (!status.ok()) {
        return status;
    }
    return Promotion{promoted, right.id};
}

Status checkInsertArgs(TreeKind kind, const TreeRoot& root, std::uint16_t maxHeight,
                       IndexKey key, std::size_t valueSize) {
    if (valueSize != valueWidth(kind) || (kind == TreeKind::Users && key.lo != 0)) {
        return Status(StatusCode::InvalidArgument,
                      "a " + kindName(kind) + " index entry takes a " +
                          std::to_string(keyWidth(kind)) + "-byte key and a " +
                          std::to_string(valueWidth(kind)) + "-byte value");
    }
    if (root.height > maxHeight) {
        return Status(StatusCode::InvalidArgument,
                      kindName(kind) + " index has height " + std::to_string(root.height) +
                          ", above its maximum " + std::to_string(maxHeight));
    }
    return checkRootHeight(kind, root, maxHeight);
}

// A read-only descent first, so a refused insert touches no page.
// post: path holds the nodes from the root to the leaf; leafPos is the slot
//       key takes in that leaf; InvalidArgument when the leaf holds key
Status descendForInsert(NodeAccess& access, TreeKind kind, const TreeRoot& root, IndexKey key,
                        std::vector<PathStep>& path, std::size_t& leafPos) {
    PageBuffer page{};
    PageId id = root.root;
    bool rightmost = true;
    for (std::uint16_t level = root.height; level-- > 0;) {
        const Status status = readNode(access, id, kind, level, page);
        if (!status.ok()) {
            return status;
        }
        const std::size_t count = nodeCount(page);
        PathStep step{id, 0, count == capacityAt(kind, level), rightmost};
        if (level > 0) {
            step.child = childIndexFor(page, kind, level, key);
            rightmost = rightmost && step.child == count;
            id = childPage(page, kind, level, step.child);
        } else {
            leafPos = lowerBound(page, kind, 0, key);
            if (leafHolds(page, kind, leafPos, key)) {
                return Status(StatusCode::InvalidArgument,
                              kindName(kind) + " index already holds " + keyText(kind, key));
            }
        }
        path.push_back(step);
    }
    return Status::okStatus();
}

// post: a new root above old holds the promoted key; the height grows by one
//       and root.entries counts the inserted key
Status growRoot(NodeAccess& access, TreeKind kind, TreeRoot& root, const Node& old,
                const Promotion& promoted) {
    Node newRoot;
    newRoot.level = static_cast<std::uint16_t>(old.level + 1);
    newRoot.link = old.id;
    newRoot.keys.push_back(promoted.key);
    newRoot.children.push_back(promoted.right);
    const Status status = createNode(access, newRoot, kind);
    if (!status.ok()) {
        return status;
    }
    root.root = newRoot.id;
    ++root.height;
    ++root.entries;
    return Status::okStatus();
}

// post: node is the parent named by step, holding the promoted key and child
//       at inserted
Status loadParentWith(NodeAccess& access, TreeKind kind, const PathStep& step, Node& node,
                      std::size_t& inserted, const Promotion& promoted) {
    const std::uint16_t parentLevel = static_cast<std::uint16_t>(node.level + 1);
    Result<Node> parent = loadForChange(access, step.id, kind, parentLevel);
    if (!parent.ok()) {
        return parent.status();
    }
    node = std::move(parent).value();
    inserted = step.child;
    node.keys.insert(node.keys.begin() + signedIndex(inserted), promoted.key);
    node.children.insert(node.children.begin() + signedIndex(inserted), promoted.right);
    return Status::okStatus();
}

// pre: path and leafPos come from descendForInsert for key
// post: key and value sit in the leaf, every split on the path is stored and
//       root.entries counts the new entry
Status propagateInsert(NodeAccess& access, TreeKind kind, TreeRoot& root,
                       const std::vector<PathStep>& path, std::size_t leafPos, IndexKey key,
                       std::span<const std::byte> value) {
    Result<Node> leaf = loadForChange(access, path.back().id, kind, 0);
    if (!leaf.ok()) {
        return leaf.status();
    }
    Node node = std::move(leaf).value();
    node.keys.insert(node.keys.begin() + signedIndex(leafPos), key);
    node.values.insert(node.values.begin() + signedIndex(leafPos * value.size()), value.begin(),
                       value.end());
    std::size_t inserted = leafPos;
    for (std::size_t depth = path.size(); depth-- > 0;) {
        if (node.keys.size() <= capacityAt(kind, node.level)) {
            const Status stored = storeNode(access, node, kind);
            if (stored.ok()) {
                ++root.entries;
            }
            return stored;
        }
        Result<Promotion> promoted =
            node.level == 0 ? splitLeaf(access, node, kind, inserted, path[depth].rightmost)
                            : splitInternal(access, node, kind, inserted, path[depth].rightmost);
        if (!promoted.ok()) {
            return promoted.status();
        }
        if (depth == 0) {
            return growRoot(access, kind, root, node, promoted.value());
        }
        const Status status =
            loadParentWith(access, kind, path[depth - 1], node, inserted, promoted.value());
        if (!status.ok()) {
            return status;
        }
    }
    return Status(StatusCode::Corruption, nodeName(root.root) + ": insert left the root path");
}

// post: visit is called for the entries of the leaf in page from pos on until
//       it returns false; true when the scan goes on to the next leaf
bool visitLeafFrom(ConstPageSpan page, TreeKind kind, std::size_t pos,
                   const ScanCallback& visit) {
    const std::size_t count = nodeCount(page);
    const std::size_t width = valueWidth(kind);
    for (; pos < count; ++pos) {
        const std::size_t offset = entryOffset(kind, 0, pos);
        const std::span<const std::byte> value = page.subspan(offset + keyWidth(kind), width);
        if (!visit(readKey(page, offset, kind), value)) {
            return false;
        }
    }
    return true;
}

Status checkBulkInput(TreeKind kind, std::span<const IndexKey> keys, std::size_t valueBytes) {
    if (valueBytes != keys.size() * valueWidth(kind)) {
        return Status(StatusCode::InvalidArgument,
                      "bulk build of " + std::to_string(keys.size()) + " keys got " +
                          std::to_string(valueBytes) + " value bytes");
    }
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if ((i > 0 && !(keys[i - 1] < keys[i])) || (kind == TreeKind::Users && keys[i].lo != 0)) {
            return Status(StatusCode::InvalidArgument,
                          "bulk build key " + std::to_string(i) + " (" + keyText(kind, keys[i]) +
                              ") is not strictly above the key before it");
        }
    }
    return Status::okStatus();
}

// The first key and page id of every node of the level being built.
struct BuildChild {
    IndexKey first;
    PageId id = 0;
};

// post: previous (a leaf already created) links to next
Status linkLeaf(NodeAccess& access, PageId previous, PageId next) {
    Result<PageSpan> page = access.modify(previous);
    if (!page.ok()) {
        return page.status();
    }
    putU64(page.value(), kNodeLinkOffset, next);
    return Status::okStatus();
}

// post: level holds every leaf in key order, each linked to the next
Status buildLeaves(NodeAccess& access, TreeKind kind, std::span<const IndexKey> keys,
                   std::span<const std::byte> values, std::vector<BuildChild>& level) {
    const std::size_t width = valueWidth(kind);
    const std::size_t perLeaf = leafCapacity(kind);
    for (std::size_t start = 0; start < keys.size(); start += perLeaf) {
        const std::size_t end = std::min(keys.size(), start + perLeaf);
        Node leaf;
        leaf.keys.assign(keys.begin() + signedIndex(start), keys.begin() + signedIndex(end));
        leaf.values.assign(values.begin() + signedIndex(start * width),
                           values.begin() + signedIndex(end * width));
        Status status = createNode(access, leaf, kind);
        if (status.ok() && !level.empty()) {
            // The previous leaf learns its next link only now, because its
            // sibling's page id exists only once that page is created.
            status = linkLeaf(access, level.back().id, leaf.id);
        }
        if (!status.ok()) {
            return status;
        }
        level.push_back({leaf.keys.front(), leaf.id});
    }
    return Status::okStatus();
}

// pre: level holds two or more nodes at height - 1
// post: level holds the internal nodes at height that point at them
Status buildLevelAbove(NodeAccess& access, TreeKind kind, std::uint16_t height,
                       std::vector<BuildChild>& level) {
    // Children spread evenly over the fewest nodes that hold them, so no
    // internal node is left with a single child.
    const std::size_t perNode = internalCapacity(kind) + 1;
    const std::size_t nodes = (level.size() + perNode - 1) / perNode;
    std::vector<BuildChild> above;
    std::size_t next = 0;
    for (std::size_t n = 0; n < nodes; ++n) {
        const std::size_t take = level.size() / nodes + (n < level.size() % nodes ? 1 : 0);
        Node node;
        node.level = height;
        node.link = level[next].id;
        for (std::size_t j = next + 1; j < next + take; ++j) {
            node.keys.push_back(level[j].first);
            node.children.push_back(level[j].id);
        }
        const Status status = createNode(access, node, kind);
        if (!status.ok()) {
            return status;
        }
        above.push_back({level[next].first, node.id});
        next += take;
    }
    level = std::move(above);
    return Status::okStatus();
}

// The walk of verify: the leaves in key order with their next links, the key
// total and every page reached, so a page reached twice is caught.
struct VerifyWalk {
    TreeKind kind;
    NodeAccess& access;
    std::vector<std::pair<PageId, PageId>> leaves;
    std::uint64_t entries = 0;
    std::unordered_set<PageId> seen;

    // post: Ok when the keys of the node in page ascend strictly and lie in
    //       [low, high) (an absent bound is open)
    Status checkKeys(ConstPageSpan page, PageId id, std::uint16_t level,
                     std::optional<IndexKey> low, std::optional<IndexKey> high) const {
        const std::size_t count = nodeCount(page);
        for (std::size_t i = 0; i < count; ++i) {
            const IndexKey key = keyAt(page, kind, level, i);
            if (i > 0 && !(keyAt(page, kind, level, i - 1) < key)) {
                return corrupt(id, "keys out of order at entry " + std::to_string(i));
            }
            if ((low && key < *low) || (high && !(key < *high))) {
                return corrupt(id, keyText(kind, key) + " at entry " + std::to_string(i) +
                                       " lies outside the bounds its parent separators set");
            }
        }
        return Status::okStatus();
    }

    // post: every child of the internal node in page is visited with the
    //       bounds its separators set
    Status visitChildren(ConstPageSpan page, std::uint16_t level, std::optional<IndexKey> low,
                         std::optional<IndexKey> high) {
        const std::size_t count = nodeCount(page);
        const auto childLevel = static_cast<std::uint16_t>(level - 1);
        for (std::size_t child = 0; child <= count; ++child) {
            const std::optional<IndexKey> childLow =
                child == 0 ? low : std::optional<IndexKey>(keyAt(page, kind, level, child - 1));
            const std::optional<IndexKey> childHigh =
                child == count ? high : std::optional<IndexKey>(keyAt(page, kind, level, child));
            const Status status =
                visit(childPage(page, kind, level, child), childLevel, childLow, childHigh);
            if (!status.ok()) {
                return status;
            }
        }
        return Status::okStatus();
    }

    // post: Ok when the subtree at id keeps every key in [low, high) and every
    //       node is well formed. Keys are read in place, not decoded, because
    //       verify runs over every node of the tree.
    Status visit(PageId id, std::uint16_t level, std::optional<IndexKey> low,
                 std::optional<IndexKey> high) {
        if (!seen.insert(id).second) {
            return corrupt(id, "reached twice from its parents");
        }
        PageBuffer page{};
        Status status = readNode(access, id, kind, level, page);
        if (status.ok()) {
            status = checkKeys(page, id, level, low, high);
        }
        if (!status.ok() || level > 0) {
            return status.ok() ? visitChildren(page, level, low, high) : status;
        }
        leaves.emplace_back(id, getU64(page, kNodeLinkOffset));
        entries += nodeCount(page);
        return Status::okStatus();
    }

    // post: Ok when every leaf links to the leaf after it in key order and the
    //       last leaf links to none
    Status checkLeafLinks() const {
        for (std::size_t i = 0; i < leaves.size(); ++i) {
            const auto [id, link] = leaves[i];
            const PageId expected = i + 1 < leaves.size() ? leaves[i + 1].first : 0;
            if (link != expected) {
                return corrupt(id, "next-leaf link names " + linkName(link) + " where " +
                                       linkName(expected) + " follows in key order");
            }
        }
        return Status::okStatus();
    }

    static std::string linkName(PageId id) {
        return id == 0 ? std::string("no leaf") : nodeName(id);
    }
};

}  // namespace

std::string kindName(TreeKind kind) {
    return kind == TreeKind::Users ? "users" : "friendships";
}

std::size_t keyWidth(TreeKind kind) {
    return kind == TreeKind::Users ? 8 : 16;
}

std::size_t valueWidth(TreeKind kind) {
    return kind == TreeKind::Users ? 10 : 0;
}

std::size_t leafCapacity(TreeKind kind) {
    return (kPageSize - kNodeEntriesOffset) / (keyWidth(kind) + valueWidth(kind));
}

std::size_t internalCapacity(TreeKind kind) {
    return (kPageSize - kNodeEntriesOffset) / (keyWidth(kind) + 8);
}

std::uint16_t bulkBuildHeight(TreeKind kind, std::size_t keys) {
    const std::size_t perLeaf = leafCapacity(kind);
    const std::size_t perNode = internalCapacity(kind) + 1;
    std::size_t nodes = std::max<std::size_t>(1, (keys + perLeaf - 1) / perLeaf);
    std::uint16_t height = 1;
    while (nodes > 1) {
        nodes = (nodes + perNode - 1) / perNode;
        ++height;
    }
    return height;
}

std::string nodeName(PageId id) {
    if (isIndexPageId(id)) {
        return "index page " + std::to_string(indexPageNumber(id)) + " (page id " +
               std::to_string(id) + ")";
    }
    return "page " + std::to_string(id);
}

Result<ConstPageSpan> NodeAccess::view(PageId id, PageSpan scratch) {
    const Status status = read(id, scratch);
    if (!status.ok()) {
        return status;
    }
    return ConstPageSpan(scratch);
}

BTree::BTree(TreeKind kind, std::uint16_t maxHeight) : kind_(kind), maxHeight_(maxHeight) {}

Status BTree::initEmpty(NodeAccess& nodes, TreeRoot& root) const {
    Node leaf;
    const Status created = createNode(nodes, leaf, kind_);
    if (!created.ok()) {
        return created;
    }
    root = TreeRoot{leaf.id, 1, 0};
    return Status::okStatus();
}

Status BTree::insert(NodeAccess& nodes, TreeRoot& root, IndexKey key,
                     std::span<const std::byte> value) const {
    Status status = checkInsertArgs(kind_, root, maxHeight_, key, value.size());
    if (!status.ok()) {
        return status;
    }
    std::vector<PathStep> path;
    std::size_t leafPos = 0;
    status = descendForInsert(nodes, kind_, root, key, path, leafPos);
    if (!status.ok()) {
        return status;
    }
    const bool pathFull = std::ranges::all_of(path, &PathStep::full);
    if (root.height == maxHeight_ && pathFull) {
        return Status(StatusCode::InvalidArgument, kindName(kind_) + " index is full at height " +
                                                       std::to_string(root.height));
    }
    return propagateInsert(nodes, kind_, root, path, leafPos, key, value);
}

Result<bool> BTree::erase(NodeAccess& nodes, TreeRoot& root, IndexKey key) const {
    PageBuffer scratch;
    PageId leafId = 0;
    Result<ConstPageSpan> leafPage =
        descendToLeaf(nodes, kind_, root, maxHeight_, key, scratch, leafId);
    if (!leafPage.ok()) {
        return leafPage.status();
    }
    const std::size_t pos = lowerBound(leafPage.value(), kind_, 0, key);
    if (!leafHolds(leafPage.value(), kind_, pos, key)) {
        return false;
    }
    Result<Node> leaf = loadForChange(nodes, leafId, kind_, 0);
    if (!leaf.ok()) {
        return leaf.status();
    }
    Node node = std::move(leaf).value();
    const std::size_t width = valueWidth(kind_);
    node.keys.erase(node.keys.begin() + signedIndex(pos));
    node.values.erase(node.values.begin() + signedIndex(pos * width),
                      node.values.begin() + signedIndex((pos + 1) * width));
    const Status status = storeNode(nodes, node, kind_);
    if (!status.ok()) {
        return status;
    }
    --root.entries;
    return true;
}

// The scratch buffers below are not zero-filled: a node access either hands
// out its own bytes or fills scratch whole before anything reads it.
Result<std::optional<IndexValue>> BTree::find(NodeAccess& nodes, const TreeRoot& root,
                                              IndexKey key) const {
    PageBuffer scratch;
    PageId leafId = 0;
    Result<ConstPageSpan> leaf =
        descendToLeaf(nodes, kind_, root, maxHeight_, key, scratch, leafId);
    if (!leaf.ok()) {
        return leaf.status();
    }
    const ConstPageSpan page = leaf.value();
    const std::size_t pos = lowerBound(page, kind_, 0, key);
    if (!leafHolds(page, kind_, pos, key)) {
        return std::optional<IndexValue>{};
    }
    const auto value = std::span<const std::byte>(page).subspan(
        entryOffset(kind_, 0, pos) + keyWidth(kind_), valueWidth(kind_));
    return std::optional<IndexValue>(IndexValue(value.begin(), value.end()));
}

Status BTree::scanFrom(NodeAccess& nodes, const TreeRoot& root, IndexKey from,
                       const ScanCallback& callback) const {
    PageBuffer scratch;
    PageId leafId = 0;
    Result<ConstPageSpan> leaf =
        descendToLeaf(nodes, kind_, root, maxHeight_, from, scratch, leafId);
    if (!leaf.ok()) {
        return leaf.status();
    }
    // Emptied leaves stay linked, so a link cycle through empty leaves would
    // never meet a key that stops the scan; every visited leaf is remembered,
    // which bounds the loop by the number of distinct leaves.
    VisitedLeaves visited(leafId);
    std::size_t pos = lowerBound(leaf.value(), kind_, 0, from);
    while (visitLeafFrom(leaf.value(), kind_, pos, callback)) {
        const PageId next = getU64(leaf.value(), kNodeLinkOffset);
        if (next == 0) {
            return Status::okStatus();
        }
        if (!visited.insert(next)) {
            return corrupt(leafId, "next-leaf link returns to " + nodeName(next));
        }
        leaf = viewNode(nodes, next, kind_, 0, scratch);
        if (!leaf.ok()) {
            return leaf.status();
        }
        leafId = next;
        pos = 0;
    }
    return Status::okStatus();
}

Status BTree::bulkBuild(NodeAccess& nodes, TreeRoot& root, std::span<const IndexKey> keys,
                        std::span<const std::byte> values) const {
    Status status = checkBulkInput(kind_, keys, values.size());
    if (!status.ok()) {
        return status;
    }
    if (keys.empty()) {
        return initEmpty(nodes, root);
    }
    std::vector<BuildChild> level;
    status = buildLeaves(nodes, kind_, keys, values, level);
    if (!status.ok()) {
        return status;
    }
    std::uint16_t height = 1;
    while (level.size() > 1) {
        if (height == maxHeight_) {
            return Status(StatusCode::InvalidArgument,
                          kindName(kind_) + " index of " + std::to_string(keys.size()) +
                              " keys needs more than " + std::to_string(maxHeight_) + " levels");
        }
        status = buildLevelAbove(nodes, kind_, height, level);
        if (!status.ok()) {
            return status;
        }
        ++height;
    }
    root = TreeRoot{level.front().id, height, keys.size()};
    return Status::okStatus();
}

Status BTree::verify(NodeAccess& nodes, const TreeRoot& root) const {
    Status status = checkRootHeight(kind_, root, maxHeight_);
    if (!status.ok()) {
        return status;
    }
    // The height is at most maxHeight, so the recursion is that deep at most.
    VerifyWalk walk{kind_, nodes, {}, 0, {}};
    status = walk.visit(root.root, static_cast<std::uint16_t>(root.height - 1), std::nullopt,
                        std::nullopt);
    if (!status.ok()) {
        return status;
    }
    status = walk.checkLeafLinks();
    if (!status.ok()) {
        return status;
    }
    if (walk.entries != root.entries) {
        return corrupt(root.root, "the " + kindName(kind_) + " index holds " +
                                      std::to_string(walk.entries) +
                                      " keys but its root records " +
                                      std::to_string(root.entries));
    }
    return Status::okStatus();
}

Result<std::uint16_t> BTree::freeRootEntries(NodeAccess& nodes, const TreeRoot& root) const {
    const Status status = checkRootHeight(kind_, root, maxHeight_);
    if (!status.ok()) {
        return status;
    }
    PageBuffer scratch;
    const auto level = static_cast<std::uint16_t>(root.height - 1);
    const Result<ConstPageSpan> page = viewNode(nodes, root.root, kind_, level, scratch);
    if (!page.ok()) {
        return page.status();
    }
    return static_cast<std::uint16_t>(capacityAt(kind_, level) - nodeCount(page.value()));
}

}  // namespace graphstore::storage
