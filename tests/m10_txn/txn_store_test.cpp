#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "m10_support.h"
#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"

namespace {

using graphstore::storage::BatchOp;
using graphstore::storage::BatchStats;
using graphstore::storage::DurableStore;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::test::m10::ScratchDir;

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// A name long enough that two user records never share a page (each record
// is over half the record space of a page), so each user of a batch writes a
// page of its own.
std::string pageSizedName(std::uint64_t id) {
    return "user " + std::to_string(id) + " " + std::string(2500, 'n');
}

UserRow pageSizedUser(std::uint64_t id) {
    return UserRow{id, pageSizedName(id), 1900 + id % 100, 10000 + id, {}};
}

std::vector<BatchOp> addUserOps(std::uint64_t firstId, std::uint64_t count) {
    std::vector<BatchOp> ops;
    for (std::uint64_t id = firstId; id < firstId + count; ++id) {
        ops.push_back(BatchOp{BatchOp::AddUser, pageSizedUser(id), 0, 0});
    }
    return ops;
}

std::unique_ptr<DurableStore> mustOpen(const std::string& path) {
    auto opened = DurableStore::open(path);
    if (!opened.ok()) {
        ADD_FAILURE() << "DurableStore::open(" << path << "): " << opened.status().message();
        return nullptr;
    }
    return std::move(opened).value();
}

// What a batch of count page-sized add-user ops does on a fresh store with
// default pools.
struct Probe {
    Status status = Status::okStatus();
    BatchStats stats;
    std::uint64_t recordsBefore = 0;
    std::uint64_t recordsAfter = 0;
    std::uint64_t usersAfter = 0;
};

Probe probe(const std::filesystem::path& dir, std::uint64_t count) {
    const std::filesystem::path sub = dir / ("k" + std::to_string(count));
    std::filesystem::remove_all(sub);
    std::filesystem::create_directories(sub);
    auto store = mustOpen((sub / "store.gsdb").string());
    Probe result;
    if (!store) {
        result.status = Status(StatusCode::IoError, "open failed");
        return result;
    }
    result.recordsBefore = store->logRecordCount();
    const std::vector<BatchOp> ops = addUserOps(0, count);
    result.status = store->applyBatch(ops);
    result.stats = store->lastBatch();
    result.recordsAfter = store->logRecordCount();
    result.usersAfter = store->userCount();
    return result;
}

// M-002-S6-dpvz edge: a batch of 70 page-sized users touches more than 62
// data pages; it is InvalidArgument naming the cap, the log record count is
// unchanged and a later addUser succeeds.
TEST(TxnStore, OverDataPageCapRefusedStoreUsable_M_002_S6_dpvz) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    ASSERT_TRUE(store->addUser({0, "Ann Lee", 1990, 12345, {}}).ok());
    const std::uint64_t records = store->logRecordCount();
    const std::uintmax_t walBytes = std::filesystem::file_size(walPathFor(path));

    const std::vector<BatchOp> ops = addUserOps(1, 70);
    const Status refused = store->applyBatch(ops);
    ASSERT_FALSE(refused.ok());
    EXPECT_EQ(refused.code(), StatusCode::InvalidArgument);
    EXPECT_TRUE(contains(refused.message(), "a transaction touches more than 62 data pages"))
        << refused.message();
    EXPECT_EQ(store->logRecordCount(), records);
    EXPECT_EQ(std::filesystem::file_size(walPathFor(path)), walBytes);
    EXPECT_EQ(store->userCount(), 1u);

    const Status added = store->addUser({1, "Bo Rand", 1985, 54321, {}});
    ASSERT_TRUE(added.ok()) << added.message();
    EXPECT_EQ(store->userCount(), 2u);
    EXPECT_EQ(store->logRecordCount(), records + 1);
}

// M-002-S6-dpvz edge: on fresh default-pool stores the largest batch of K
// page-sized add-user ops that commits reports 62 data or index pages in
// lastBatch, and K+1 on a fresh store is refused naming the cap of 62 with
// nothing written.
TEST(TxnStore, LargestCommittingBatchTouchesExactlyTheCap_M_002_S6_dpvz) {
    ScratchDir dir;
    std::uint64_t lo = 1;
    std::uint64_t hi = 128;
    const Probe low = probe(dir.path(), lo);
    ASSERT_TRUE(low.status.ok()) << "K=1: " << low.status.message();
    const Probe high = probe(dir.path(), hi);
    ASSERT_FALSE(high.status.ok()) << "K=128 committed";
    // Invariant: lo commits, hi is refused.
    while (hi - lo > 1) {
        const std::uint64_t mid = lo + (hi - lo) / 2;
        if (probe(dir.path(), mid).status.ok()) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    const Probe largest = probe(dir.path(), lo);
    ASSERT_TRUE(largest.status.ok()) << "K=" << lo << ": " << largest.status.message();
    EXPECT_TRUE(largest.stats.dataPages == 62 || largest.stats.indexPages == 62)
        << "K=" << lo << " dataPages=" << largest.stats.dataPages
        << " indexPages=" << largest.stats.indexPages;
    EXPECT_EQ(largest.usersAfter, lo);

    const Probe over = probe(dir.path(), lo + 1);
    ASSERT_FALSE(over.status.ok()) << "K=" << lo + 1;
    EXPECT_EQ(over.status.code(), StatusCode::InvalidArgument);
    EXPECT_TRUE(contains(over.status.message(), "a transaction touches more than 62 data pages") ||
                contains(over.status.message(), "a transaction touches more than 62 index pages"))
        << over.status.message();
    EXPECT_EQ(over.recordsAfter, over.recordsBefore);
    EXPECT_EQ(over.usersAfter, 0u);
}

// M-002-S6-dpvz edge: a batch of 40 page-sized users and friendships among
// them commits as several log records, and a reopen after dropping the
// handle (a crash: the destructor writes nothing) holds every change.
TEST(TxnStore, MultiRecordCommitReplaysWhole_M_002_S6_dpvz) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    std::vector<BatchOp> ops = addUserOps(0, 40);
    const std::vector<std::pair<std::uint64_t, std::uint64_t>> friendships{
        {0, 1}, {1, 2}, {0, 39}, {20, 21}};
    for (const auto& [a, b] : friendships) {
        ops.push_back(BatchOp{BatchOp::AddFriendship, UserRow{}, a, b});
    }
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        const Status applied = store->applyBatch(ops);
        ASSERT_TRUE(applied.ok()) << applied.message();
        EXPECT_GE(store->lastBatch().records, 2u);
        EXPECT_EQ(store->userCount(), 40u);
        EXPECT_EQ(store->friendRecordCount(), 8u);
    }
    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    EXPECT_GE(store->lastRecovery().recordsScanned, 2u);
    EXPECT_EQ(store->lastRecovery().groupRecordsCut, 0u);
    auto rows = store->readAll();
    ASSERT_TRUE(rows.ok()) << rows.status().message();
    ASSERT_EQ(rows.value().size(), 40u);
    for (std::uint64_t id = 0; id < 40; ++id) {
        const UserRow expected = pageSizedUser(id);
        EXPECT_EQ(rows.value()[id].id, id);
        EXPECT_EQ(rows.value()[id].name, expected.name) << "user " << id;
        EXPECT_EQ(rows.value()[id].birthYear, expected.birthYear) << "user " << id;
        EXPECT_EQ(rows.value()[id].zip, expected.zip) << "user " << id;
    }
    for (const auto& [a, b] : friendships) {
        for (const auto& [from, to] : {std::pair{a, b}, std::pair{b, a}}) {
            auto friendOf = store->isFriend(from, to);
            ASSERT_TRUE(friendOf.ok()) << friendOf.status().message();
            EXPECT_TRUE(friendOf.value()) << from << " -> " << to;
        }
    }
    EXPECT_EQ(store->friendRecordCount(), 8u);
    EXPECT_TRUE(store->verifyIndex().ok());
}

// M-002-S11-dpvz keep: addUser, addFriendship and removeFriendship outside a
// transaction each append exactly one log record.
TEST(TxnStore, SingleChangesAppendOneRecordEach_M_002_S11_dpvz) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    const std::uint64_t start = store->logRecordCount();
    ASSERT_TRUE(store->addUser({0, "Ann Lee", 1990, 12345, {}}).ok());
    EXPECT_EQ(store->logRecordCount(), start + 1);
    ASSERT_TRUE(store->addUser({1, "Bo Rand", 1985, 54321, {}}).ok());
    EXPECT_EQ(store->logRecordCount(), start + 2);
    ASSERT_TRUE(store->addFriendship(0, 1).ok());
    EXPECT_EQ(store->logRecordCount(), start + 3);
    ASSERT_TRUE(store->removeFriendship(0, 1).ok());
    EXPECT_EQ(store->logRecordCount(), start + 4);
}

}  // namespace
