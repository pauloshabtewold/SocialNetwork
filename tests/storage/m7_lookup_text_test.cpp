#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/index_file.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"
#include "index_test_support.h"

namespace {

using graphstore::storage::ConstPageSpan;
using graphstore::storage::decodeIndexMeta;
using graphstore::storage::decodeUserRecord;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::encodeUserRecord;
using graphstore::storage::getU16;
using graphstore::storage::getU64;
using graphstore::storage::kIndexPageFlag;
using graphstore::storage::kPageSize;
using graphstore::storage::PageId;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::putU16;
using graphstore::storage::putU64;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::test::TempDir;
using graphstore::test::durable::Bytes;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::pageTypesInFileOrder;
using graphstore::test::durable::readBytes;
using graphstore::test::durable::writeBytes;
using graphstore::test::index::idxPathOf;

// Users leaf entries (PD-006 layout): count u16 at 32, entries from byte 48,
// each an 8-byte id then a 10-byte value of page u64 and slot u16.
constexpr std::size_t kLeafCountOffset = 32;
constexpr std::size_t kLeafEntries = 48;
constexpr std::size_t kLeafEntry = 18;

UserRow roundTrip(const UserRow& row) {
    const std::vector<std::byte> record = encodeUserRecord(row);
    auto decoded = decodeUserRecord(record, "names.gsdb", 1, 0);
    EXPECT_TRUE(decoded.ok()) << decoded.status().message();
    return decoded.ok() ? std::move(decoded).value() : UserRow{};
}

// M-002-S6-pnvy
TEST(M7_LookupText, M_002_S6_pnvy_decodeKeepsEveryByteOfA255ByteName) {
    std::string name;
    for (int value = 0; value <= 254; ++value) {
        name.push_back(static_cast<char>(static_cast<unsigned char>(value)));
    }
    ASSERT_EQ(name.size(), 255u);
    const UserRow decoded = roundTrip({7, name, 1971, 94110, {}});
    ASSERT_EQ(decoded.name.size(), 255u);
    for (std::size_t i = 0; i < 255; ++i) {
        ASSERT_EQ(static_cast<unsigned char>(decoded.name[i]), i) << "byte " << i;
    }
    EXPECT_EQ(decoded.id, 7u);
    EXPECT_EQ(decoded.birthYear, 1971u);
    EXPECT_EQ(decoded.zip, 94110u);
}

// M-002-S6-pnvy
TEST(M7_LookupText, M_002_S6_pnvy_decodeKeepsAnEmptyName) {
    const UserRow decoded = roundTrip({3, "", 2001, 10001, {}});
    EXPECT_TRUE(decoded.name.empty());
    EXPECT_EQ(decoded.id, 3u);
    EXPECT_EQ(decoded.birthYear, 2001u);
    EXPECT_EQ(decoded.zip, 10001u);
}

struct LeafEntry {
    std::size_t fileOffset = 0;  // offset of the leaf page in <path>.idx
    std::size_t index = 0;       // entry index inside the leaf
};

class TamperedUsersEntry : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = (dir_.path() / "store.gsdb").string();
        idx_ = idxPathOf(path_);
        auto store = mustOpen(path_);
        ASSERT_NE(store, nullptr);
        for (std::uint64_t id = 0; id < 3; ++id) {
            const auto added = store->addUser({id, "user " + std::to_string(id), 1980, 20000, {}});
            ASSERT_TRUE(added.ok()) << added.message();
        }
        ASSERT_TRUE(store->addFriendship(0, 1).ok());
        ASSERT_TRUE(store->addFriendship(1, 2).ok());
        const auto closed = store->close();
        ASSERT_TRUE(closed.ok()) << closed.message();
    }

    // post: where user id's entry sits in the users tree leaf of <path>.idx
    LeafEntry findEntry(std::uint64_t id) {
        const Bytes bytes = readBytes(idx_);
        EXPECT_GE(bytes.size(), kPageSize);
        auto meta = decodeIndexMeta(ConstPageSpan(bytes.data(), kPageSize), idx_);
        EXPECT_TRUE(meta.ok()) << meta.status().message();
        if (!meta.ok()) {
            return {};
        }
        EXPECT_EQ(meta.value().users.height, 1u) << "three users fit one leaf";
        const std::size_t offset = (meta.value().users.root & ~kIndexPageFlag) * kPageSize;
        const ConstPageSpan leaf(bytes.data() + offset, kPageSize);
        const std::uint16_t count = getU16(leaf, kLeafCountOffset);
        for (std::size_t i = 0; i < count; ++i) {
            if (getU64(leaf, kLeafEntries + i * kLeafEntry) == id) {
                return {offset, i};
            }
        }
        ADD_FAILURE() << "no users entry for " << id;
        return {};
    }

    std::pair<std::uint64_t, std::uint16_t> entryValue(const LeafEntry& at) {
        const Bytes bytes = readBytes(idx_);
        const ConstPageSpan leaf(bytes.data() + at.fileOffset, kPageSize);
        const std::size_t value = kLeafEntries + at.index * kLeafEntry + 8;
        return {getU64(leaf, value), getU16(leaf, value + 8)};
    }

    // Rewrites the value of the entry and reseals the leaf's checksum.
    void rewriteEntry(const LeafEntry& at, std::uint64_t page, std::uint16_t slot) {
        Bytes bytes = readBytes(idx_);
        PageSpan leaf(bytes.data() + at.fileOffset, kPageSize);
        const std::size_t value = kLeafEntries + at.index * kLeafEntry + 8;
        putU64(leaf, value, page);
        putU16(leaf, value + 8, slot);
        graphstore::storage::sealChecksum(leaf);
        writeBytes(idx_, bytes);
    }

    // Opens with a 16-frame index pool, rewrites user 1's entry on disk before
    // any lookup and returns the findUser(1) status message, expecting
    // Corruption.
    std::string corruptionAfterTamper(std::uint64_t page, std::uint16_t slot) {
        DurableOptions options;
        options.indexCacheBytes = 16 * kPageSize;
        auto store = mustOpen(path_, options);
        EXPECT_NE(store, nullptr);
        if (store == nullptr) {
            return {};
        }
        rewriteEntry(findEntry(1), page, slot);
        auto found = store->findUser(1);
        EXPECT_FALSE(found.ok()) << "findUser(1) succeeded through a tampered entry";
        if (found.ok()) {
            return {};
        }
        EXPECT_EQ(found.status().code(), StatusCode::Corruption) << found.status().message();
        return found.status().message();
    }

    TempDir dir_;
    std::string path_;
    std::string idx_;
};

// M-002-S7-pnvy
TEST_F(TamperedUsersEntry, M_002_S7_pnvy_entryPastTheUserPages) {
    const std::uint64_t page = 9999;
    EXPECT_EQ(corruptionAfterTamper(page, 0),
              idx_ + ": user 1 points at page 9999 slot 0, past the user pages of " + path_);
}

// M-002-S7-pnvy
TEST_F(TamperedUsersEntry, M_002_S7_pnvy_entryAtAFriendshipPage) {
    const std::vector<PageType> types = pageTypesInFileOrder(path_);
    std::size_t friendPage = 0;
    for (std::size_t i = 0; i < types.size(); ++i) {
        if (types[i] == PageType::FriendRecords) {
            friendPage = i;
            break;
        }
    }
    ASSERT_NE(friendPage, 0u) << "the store has no friendship page";
    EXPECT_EQ(corruptionAfterTamper(friendPage, 0),
              idx_ + ": user 1 points at page " + std::to_string(friendPage) +
                  " slot 0, which is not a user records page");
}

// M-002-S7-pnvy
TEST_F(TamperedUsersEntry, M_002_S7_pnvy_entryAtAnotherUsersRecord) {
    const auto [page, slot] = entryValue(findEntry(2));
    ASSERT_NE(page, 0u);
    EXPECT_EQ(corruptionAfterTamper(page, slot),
              idx_ + ": user 1 points at page " + std::to_string(page) + " slot " +
                  std::to_string(slot) + ", which holds user 2");
}

}  // namespace
