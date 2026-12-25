#ifndef GRAPHSTORE_TESTS_STORAGE_BTREE_TEST_SUPPORT_H
#define GRAPHSTORE_TESTS_STORAGE_BTREE_TEST_SUPPORT_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "storage/btree.h"
#include "storage/page.h"
#include "storage/status.h"

namespace graphstore::test::btree {

using storage::IndexKey;
using storage::IndexValue;
using storage::kIndexPageFlag;
using storage::kPageSize;
using storage::PageId;
using storage::PageSpan;
using storage::PageType;
using storage::Result;
using storage::Status;
using storage::StatusCode;

using PageBytes = std::array<std::byte, kPageSize>;

// Node pages in a map, with no checksum and no scratch copies: modify hands
// out the stored page itself. Counts the distinct pages one operation
// modifies or creates.
class MemoryNodes : public storage::NodeAccess {
public:
    Status read(PageId id, PageSpan out) override {
        auto it = pages.find(id);
        if (it == pages.end()) {
            std::fill(out.begin(), out.end(), std::byte{0});
            return Status(StatusCode::OutOfRange, "no node " + std::to_string(id));
        }
        std::copy(it->second.begin(), it->second.end(), out.begin());
        return Status::okStatus();
    }

    Result<PageSpan> modify(PageId id) override {
        auto it = pages.find(id);
        if (it == pages.end()) {
            return Status(StatusCode::OutOfRange, "no node " + std::to_string(id));
        }
        modified.insert(id);
        return PageSpan(it->second);
    }

    Result<PageSpan> create(PageType type) override {
        const PageId id = nextId++;
        PageBytes& page = pages[id];
        page.fill(std::byte{0});
        storage::initPage(PageSpan(page), id, type);
        created.push_back(id);
        return PageSpan(page);
    }

    void resetCounts() {
        modified.clear();
        created.clear();
    }

    // post: distinct pages modified or created since resetCounts
    std::size_t touched() const {
        std::set<PageId> all(modified.begin(), modified.end());
        all.insert(created.begin(), created.end());
        return all.size();
    }

    std::map<PageId, PageBytes> pages;
    std::set<PageId> modified;
    std::vector<PageId> created;
    PageId nextId = kIndexPageFlag | 1;
};

// Node header fields (PD-006 layout).
inline std::uint16_t nodeCount(const PageBytes& page) {
    return storage::getU16(page, 32);
}
inline std::uint16_t nodeLevel(const PageBytes& page) {
    return storage::getU16(page, 36);
}
inline PageId nodeNextOrLeftmost(const PageBytes& page) {
    return storage::getU64(page, 40);
}

inline IndexKey usersKey(std::uint64_t id) {
    return IndexKey{id, 0};
}

// A users value: page u64 then slot u16, derived from the id.
inline IndexValue usersValue(std::uint64_t id) {
    IndexValue value(10, std::byte{0});
    storage::putU64(value, 0, id * 7 + 1);
    storage::putU16(value, 8, static_cast<std::uint16_t>(id % 300));
    return value;
}

// post: the leaf ids in next-link order, starting at the leftmost leaf
//       reached through leftmost children; stops after pages.size() + 1 hops
inline std::vector<PageId> leafChain(const MemoryNodes& nodes, PageId root) {
    std::vector<PageId> leaves;
    PageId id = root;
    std::size_t guard = 0;
    while (nodes.pages.count(id) == 1 && nodeLevel(nodes.pages.at(id)) > 0 &&
           guard++ <= nodes.pages.size()) {
        id = nodeNextOrLeftmost(nodes.pages.at(id));
    }
    guard = 0;
    while (id != 0 && nodes.pages.count(id) == 1 && guard++ <= nodes.pages.size()) {
        leaves.push_back(id);
        id = nodeNextOrLeftmost(nodes.pages.at(id));
    }
    return leaves;
}

}  // namespace graphstore::test::btree

#endif
