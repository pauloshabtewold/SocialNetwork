#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "m11f_support.h"
#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"

namespace {

namespace fs = std::filesystem;

using graphstore::storage::BatchOp;
using graphstore::storage::CrashPoint;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::kWalHeaderSize;
using graphstore::storage::Lsn;
using graphstore::storage::ShippedRecord;
using graphstore::storage::splitShipped;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::test::m11f::ScratchDir;

using Rows = std::vector<UserRow>;

constexpr std::size_t kNoLimit = std::size_t{1} << 30;

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// A name long enough that two user records never share a page, so each user
// of a batch writes a page of its own and a large batch spans records.
std::string pageSizedName(std::uint64_t id) {
    return "user " + std::to_string(id) + " " + std::string(2500, 'n');
}

std::unique_ptr<DurableStore> mustOpen(const std::string& path, DurableOptions options = {}) {
    auto opened = DurableStore::open(path, options);
    if (!opened.ok()) {
        ADD_FAILURE() << "DurableStore::open(" << path << "): " << opened.status().message();
        return nullptr;
    }
    return std::move(opened).value();
}

Rows rowsOf(DurableStore& store) {
    auto rows = store.readAll();
    EXPECT_TRUE(rows.ok()) << rows.status().message();
    return rows.ok() ? rows.value() : Rows{};
}

// A leader and a follower that took the leader's first user; the test then
// writes more on the leader and applies what it ships on a follower opened
// with CrashPoint::ReplAfterFirstRecordSync. The crash point sits after the
// first record's sync and before the second record's write, so the follower
// log ending with exactly the first record shows that no record is written
// before the one ahead of it is synced: a crash at any moment of the batch
// leaves at most the last written record unsynced, and so torn.
class ShippedSync : public ::testing::Test {
protected:
    void SetUp() override {
        leaderPath_ = (dir_.path() / "leader.gsdb").string();
        followerPath_ = (dir_.path() / "follower.gsdb").string();
        leader_ = mustOpen(leaderPath_);
        ASSERT_NE(leader_, nullptr);
        auto follower = mustOpen(followerPath_);
        ASSERT_NE(follower, nullptr);
        ASSERT_TRUE(leader_->addUser(UserRow{0, "Ada", 1990, 10000, {}}).ok());
        auto first = leader_->shipRecords(follower->nextLsn(), kNoLimit);
        ASSERT_TRUE(first.ok()) << first.status().message();
        ASSERT_TRUE(follower->applyShipped(first.value().bytes).ok());
        before_ = rowsOf(*follower);
        nextBefore_ = follower->nextLsn();
        ASSERT_TRUE(follower->close().ok());
    }

    // post: what the leader ships from the follower's next LSN, split into
    //       records, applied on a follower stopped at the crash point; the
    //       follower's log then holds the log header and the first shipped
    //       record only
    void applyAndCrash(std::string* shipped, std::vector<ShippedRecord>* records) {
        auto batch = leader_->shipRecords(nextBefore_, kNoLimit);
        ASSERT_TRUE(batch.ok()) << batch.status().message();
        *shipped = batch.value().bytes;
        auto split = splitShipped(*shipped);
        ASSERT_TRUE(split.ok()) << split.status().message();
        *records = split.value();
        ASSERT_GE(records->size(), 2u);

        DurableOptions options;
        options.crashPoint = CrashPoint::ReplAfterFirstRecordSync;
        auto follower = mustOpen(followerPath_, options);
        ASSERT_NE(follower, nullptr);
        const Status applied = follower->applyShipped(*shipped);
        ASSERT_FALSE(applied.ok());
        EXPECT_EQ(applied.code(), StatusCode::IoError);
        EXPECT_TRUE(contains(applied.message(), "simulated crash at ReplAfterFirstRecordSync"))
            << applied.message();
        follower.reset();

        EXPECT_EQ(fs::file_size(walPathFor(followerPath_)),
                  kWalHeaderSize + records->front().length);
    }

    ScratchDir dir_;
    std::string leaderPath_;
    std::string followerPath_;
    std::unique_ptr<DurableStore> leader_;
    Rows before_;
    Lsn nextBefore_ = 0;
};

// Three single-record groups: the crash leaves the first group synced, the
// reopened follower holds it and one more apply brings it level.
TEST_F(ShippedSync, ClosedGroupsSyncedOneRecordAtATime) {
    for (std::uint64_t id = 1; id < 4; ++id) {
        ASSERT_TRUE(
            leader_->addUser(UserRow{id, "User " + std::to_string(id), 1990, 10000 + id, {}})
                .ok());
    }
    std::string shipped;
    std::vector<ShippedRecord> records;
    applyAndCrash(&shipped, &records);
    if (HasFatalFailure()) {
        return;
    }
    ASSERT_EQ(records.size(), 3u);

    auto follower = mustOpen(followerPath_);
    ASSERT_NE(follower, nullptr);
    EXPECT_EQ(follower->lastRecovery().groupRecordsCut, 0u);
    EXPECT_EQ(follower->nextLsn(), nextBefore_ + 1);
    Rows expected = before_;
    expected.push_back(UserRow{1, "User 1", 1990, 10001, {}});
    EXPECT_EQ(rowsOf(*follower), expected);

    auto rest = leader_->shipRecords(follower->nextLsn(), kNoLimit);
    ASSERT_TRUE(rest.ok()) << rest.status().message();
    const Status applied = follower->applyShipped(rest.value().bytes);
    ASSERT_TRUE(applied.ok()) << applied.message();
    EXPECT_EQ(rowsOf(*follower), rowsOf(*leader_));
    EXPECT_EQ(follower->nextLsn(), leader_->nextLsn());
}

// One group of several records: the crash leaves its first record synced
// with the group open, the reopened follower cuts it (groupRecordsCut 1) and
// opens as before the batch, and one more apply brings it level.
TEST_F(ShippedSync, OpenGroupSyncedOneRecordAtATimeIsCut) {
    std::vector<BatchOp> ops;
    for (std::uint64_t id = 1; id < 56; ++id) {
        ops.push_back(BatchOp{BatchOp::AddUser, UserRow{id, pageSizedName(id), 1990, 12345, {}},
                              0, 0});
    }
    const Status batched = leader_->applyBatch(ops);
    ASSERT_TRUE(batched.ok()) << batched.message();
    ASSERT_GE(leader_->lastBatch().records, 2u);

    std::string shipped;
    std::vector<ShippedRecord> records;
    applyAndCrash(&shipped, &records);
    if (HasFatalFailure()) {
        return;
    }
    EXPECT_TRUE(records.front().more);

    auto follower = mustOpen(followerPath_);
    ASSERT_NE(follower, nullptr);
    EXPECT_EQ(follower->lastRecovery().groupRecordsCut, 1u);
    EXPECT_EQ(follower->nextLsn(), nextBefore_);
    EXPECT_EQ(rowsOf(*follower), before_);

    const Status applied = follower->applyShipped(shipped);
    ASSERT_TRUE(applied.ok()) << applied.message();
    EXPECT_EQ(rowsOf(*follower), rowsOf(*leader_));
    EXPECT_EQ(follower->nextLsn(), leader_->nextLsn());
}

}  // namespace
