#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "m11_support.h"
#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"

namespace {

using graphstore::storage::BatchOp;
using graphstore::storage::CrashPoint;
using graphstore::storage::crashPointName;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::Lsn;
using graphstore::storage::Status;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::test::m11::fileBytes;
using graphstore::test::m11::rawRecords;
using graphstore::test::m11::ScratchDir;
using graphstore::test::m11::writeFileBytes;

using Rows = std::vector<UserRow>;

constexpr std::size_t kNoLimit = std::size_t{1} << 30;

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

UserRow newUser(std::uint64_t id, std::string name) {
    return UserRow{id, std::move(name), 1980 + id, 10000 + id, {}};
}

// A leader store and a follower store in one scratch dir. SetUp gives the
// leader three users, checkpoints it so its log starts past LSN 1, and adds
// a friendship; history_ holds the leader's rows before its first write and
// after each write, the prefixes a follower may hold.
class ReplFollower : public ::testing::Test {
protected:
    void SetUp() override {
        leaderPath_ = (dir_.path() / "leader.gsdb").string();
        followerPath_ = (dir_.path() / "follower.gsdb").string();
        snapshotPath_ = followerPath_ + ".repl-snapshot";
        auto opened = DurableStore::open(leaderPath_);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        leader_ = std::move(opened).value();
        record();
        for (std::uint64_t id = 0; id < 3; ++id) {
            ASSERT_TRUE(leader_->addUser(newUser(id, "User " + std::to_string(id))).ok());
            record();
        }
        ASSERT_TRUE(leader_->checkpoint().ok());
        ASSERT_TRUE(leader_->addFriendship(0, 1).ok());
        record();
    }

    void record() {
        auto rows = leader_->readAll();
        ASSERT_TRUE(rows.ok()) << rows.status().message();
        history_.push_back(rows.value());
    }

    Rows rowsOf(DurableStore& store) {
        auto rows = store.readAll();
        EXPECT_TRUE(rows.ok()) << rows.status().message();
        return rows.ok() ? rows.value() : Rows{};
    }

    bool inHistory(const Rows& rows) const {
        return std::find(history_.begin(), history_.end(), rows) != history_.end();
    }

    void openFollower(CrashPoint point = CrashPoint::None) {
        DurableOptions options;
        options.crashPoint = point;
        auto opened = DurableStore::open(followerPath_, options);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        follower_ = std::move(opened).value();
    }

    // post: the leader's current data pages installed on the follower
    void installLeaderSnapshot(DurableStore& follower, Status* result) {
        auto snapshot = leader_->snapshotData();
        ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
        writeFileBytes(snapshotPath_, snapshot.value().bytes);
        Rows rows;
        *result = follower.installSnapshot(snapshotPath_, snapshot.value().nextLsn, &rows);
    }

    // One subscribe at store level: what the leader ships for the
    // follower's next LSN, a snapshot when the leader reports needSnapshot,
    // applied on the follower; then both stores hold the same rows.
    void bringLevel() {
        auto shipped = leader_->shipRecords(follower_->nextLsn(), kNoLimit);
        ASSERT_TRUE(shipped.ok()) << shipped.status().message();
        Rows rows;
        if (shipped.value().needSnapshot) {
            Status installed = Status::okStatus();
            installLeaderSnapshot(*follower_, &installed);
            ASSERT_TRUE(installed.ok()) << installed.message();
        } else if (!shipped.value().bytes.empty()) {
            const Status applied = follower_->applyShipped(shipped.value().bytes, &rows);
            ASSERT_TRUE(applied.ok()) << applied.message();
            EXPECT_EQ(rows, rowsOf(*leader_));
        }
        EXPECT_EQ(rowsOf(*follower_), rowsOf(*leader_));
        EXPECT_EQ(follower_->nextLsn(), leader_->nextLsn());
    }

    // The follower holds a snapshot of the leader as SetUp left it, then the
    // leader makes three more writes; the follower, opened with point,
    // applies them and stops at point; reopened, it holds a prefix of the
    // leader history, and one subscribe brings it level.
    void crashDuringApply(CrashPoint point) {
        openFollower();
        Status installed = Status::okStatus();
        installLeaderSnapshot(*follower_, &installed);
        ASSERT_TRUE(installed.ok()) << installed.message();
        ASSERT_TRUE(follower_->close().ok());
        follower_.reset();

        ASSERT_TRUE(leader_->addUser(newUser(3, "User 3")).ok());
        record();
        ASSERT_TRUE(leader_->addFriendship(2, 3).ok());
        record();
        ASSERT_TRUE(leader_->removeFriendship(0, 1).ok());
        record();

        openFollower(point);
        if (HasFatalFailure()) {
            return;
        }
        auto shipped = leader_->shipRecords(follower_->nextLsn(), kNoLimit);
        ASSERT_TRUE(shipped.ok()) << shipped.status().message();
        ASSERT_FALSE(shipped.value().needSnapshot);
        ASSERT_FALSE(shipped.value().bytes.empty());
        Rows rows;
        const Status applied = follower_->applyShipped(shipped.value().bytes, &rows);
        ASSERT_FALSE(applied.ok());
        EXPECT_TRUE(contains(applied.message(),
                             "simulated crash at " + std::string(crashPointName(point))))
            << applied.message();
        follower_.reset();

        openFollower();
        if (HasFatalFailure()) {
            return;
        }
        EXPECT_TRUE(inHistory(rowsOf(*follower_))) << "reopened follower holds no leader prefix";
        bringLevel();
    }

    // The follower is an empty store; installing the leader's snapshot stops
    // at point; reopened, it holds a prefix of the leader history, and after
    // one more leader write one subscribe brings it level.
    void crashDuringSnapshot(CrashPoint point) {
        openFollower(point);
        if (HasFatalFailure()) {
            return;
        }
        Status installed = Status::okStatus();
        installLeaderSnapshot(*follower_, &installed);
        if (HasFatalFailure()) {
            return;
        }
        ASSERT_FALSE(installed.ok());
        EXPECT_TRUE(contains(installed.message(),
                             "simulated crash at " + std::string(crashPointName(point))))
            << installed.message();
        follower_.reset();

        openFollower();
        if (HasFatalFailure()) {
            return;
        }
        EXPECT_TRUE(inHistory(rowsOf(*follower_))) << "reopened follower holds no leader prefix";
        ASSERT_TRUE(leader_->addUser(newUser(3, "User 3")).ok());
        record();
        bringLevel();
    }

    ScratchDir dir_;
    std::string leaderPath_;
    std::string followerPath_;
    std::string snapshotPath_;
    std::unique_ptr<DurableStore> leader_;
    std::unique_ptr<DurableStore> follower_;
    std::vector<Rows> history_;
};

// M-003-S5-dpvz edge: the follower stops at ReplAfterLogSync; reopened it
// equals a prefix of the leader history and the next subscribe brings it
// level.
TEST_F(ReplFollower, CrashAfterLogSyncReopensToPrefix_M_003_S5_dpvz) {
    crashDuringApply(CrashPoint::ReplAfterLogSync);
}

// M-003-S5-dpvz edge: the same at ReplAfterReplay.
TEST_F(ReplFollower, CrashAfterReplayReopensToPrefix_M_003_S5_dpvz) {
    crashDuringApply(CrashPoint::ReplAfterReplay);
}

// M-003-S5-dpvz edge: a snapshot install stops at SnapshotAfterWalUnlink.
TEST_F(ReplFollower, CrashAfterSnapshotWalUnlinkReopensToPrefix_M_003_S5_dpvz) {
    crashDuringSnapshot(CrashPoint::SnapshotAfterWalUnlink);
}

// M-003-S5-dpvz edge: a snapshot install stops at SnapshotAfterRename.
TEST_F(ReplFollower, CrashAfterSnapshotRenameReopensToPrefix_M_003_S5_dpvz) {
    crashDuringSnapshot(CrashPoint::SnapshotAfterRename);
}

// M-003-S5-dpvz edge: records taken from the leader log mid-group (the last
// one still carries kWalRecordMore) are refused by applyShipped, and the
// follower's log record count and data file bytes stay unchanged; the whole
// group then applies.
TEST_F(ReplFollower, UnclosedBatchRefusedNothingWritten_M_003_S5_dpvz) {
    openFollower();
    Status installed = Status::okStatus();
    installLeaderSnapshot(*follower_, &installed);
    ASSERT_TRUE(installed.ok()) << installed.message();
    const Lsn from = follower_->nextLsn();
    ASSERT_EQ(from, leader_->nextLsn());

    // 55 users of 2500-byte names touch more data pages than one record of
    // kWalMaxImages images holds, so the group spans several records.
    std::vector<BatchOp> ops;
    for (std::uint64_t i = 0; i < 55; ++i) {
        ops.push_back(BatchOp{BatchOp::AddUser, newUser(3 + i, std::string(2500, static_cast<char>('a' + i % 26))),
                              0, 0});
    }
    ASSERT_TRUE(leader_->applyBatch(ops).ok());

    const std::string log = fileBytes(walPathFor(leaderPath_));
    std::vector<graphstore::test::m11::RawRecord> group;
    for (const auto& raw : rawRecords(log, 32)) {
        if (raw.lsn >= from) {
            group.push_back(raw);
        }
    }
    ASSERT_GE(group.size(), 2u);
    ASSERT_EQ(group.front().lsn, from);
    ASSERT_EQ(group.front().flags & 1u, 1u);
    const std::string open = log.substr(group.front().offset, group.front().length);

    const std::uint64_t recordsBefore = follower_->logRecordCount();
    const std::string dataBefore = fileBytes(followerPath_);
    Rows rows;
    const Status refused = follower_->applyShipped(open, &rows);
    EXPECT_FALSE(refused.ok());
    EXPECT_EQ(follower_->logRecordCount(), recordsBefore);
    EXPECT_EQ(fileBytes(followerPath_), dataBefore);
    EXPECT_EQ(follower_->nextLsn(), from);

    auto shipped = leader_->shipRecords(from, kNoLimit);
    ASSERT_TRUE(shipped.ok()) << shipped.status().message();
    EXPECT_EQ(rawRecords(shipped.value().bytes, 0).size(), group.size());
    const Status applied = follower_->applyShipped(shipped.value().bytes, &rows);
    ASSERT_TRUE(applied.ok()) << applied.message();
    EXPECT_EQ(rowsOf(*follower_), rowsOf(*leader_));
}

}  // namespace
