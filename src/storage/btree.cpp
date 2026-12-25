#include "storage/btree.h"

namespace graphstore::storage {

namespace {

Status notImplemented() {
    return Status(StatusCode::InvalidArgument, "BTree is not implemented");
}

}  // namespace

std::size_t keyWidth(TreeKind) {
    return 0;
}

std::size_t valueWidth(TreeKind) {
    return 0;
}

std::size_t leafCapacity(TreeKind) {
    return 0;
}

std::size_t internalCapacity(TreeKind) {
    return 0;
}

BTree::BTree(TreeKind kind, std::uint16_t maxHeight) : kind_(kind), maxHeight_(maxHeight) {}

Status BTree::initEmpty(NodeAccess&, TreeRoot&) const {
    return notImplemented();
}

Status BTree::insert(NodeAccess&, TreeRoot&, IndexKey, std::span<const std::byte>) const {
    return notImplemented();
}

Result<bool> BTree::erase(NodeAccess&, TreeRoot&, IndexKey) const {
    return notImplemented();
}

Result<std::optional<IndexValue>> BTree::find(NodeAccess&, const TreeRoot&, IndexKey) const {
    return notImplemented();
}

Status BTree::scanFrom(NodeAccess&, const TreeRoot&, IndexKey, const ScanCallback&) const {
    return notImplemented();
}

Status BTree::bulkBuild(NodeAccess&, TreeRoot&, std::span<const IndexKey>,
                        std::span<const std::byte>) const {
    return notImplemented();
}

Status BTree::verify(NodeAccess&, const TreeRoot&) const {
    return notImplemented();
}

std::uint16_t BTree::freeRootEntries(NodeAccess&, const TreeRoot&) const {
    return 0;
}

}  // namespace graphstore::storage
