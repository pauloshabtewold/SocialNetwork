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

using graphstore::storage::DurableStore;
using graphstore::storage::Lsn;
using graphstore::storage::ShippedRecord;
using graphstore::storage::splitShipped;
using graphstore::storage::Status;
using graphstore::storage::UserRow;
using graphstore::test::m11f::ScratchDir;

constexpr std::size_t kNoLimit = std::size_t{1} << 30;

// A leader store with three users, one group each, and a follower store at
// the leader's first LSN that holds the first user; shipped_ holds the
// leader's records from the follower's next LSN on.
class ShippedCheck : public ::testing::Test {
protected:
    void SetUp() override {
        const std::string leaderPath = (dir_.path() / "leader.gsdb").string();
        followerPath_ = (dir_.path() / "follower.gsdb").string();
        auto leader = DurableStore::open(leaderPath);
        ASSERT_TRUE(leader.ok()) << leader.status().message();
        leader_ = std::move(leader).value();
        auto follower = DurableStore::open(followerPath_);
        ASSERT_TRUE(follower.ok()) << follower.status().message();
        follower_ = std::move(follower).value();
        ASSERT_TRUE(leader_->addUser(UserRow{0, "Ada", 1990, 10000, {}}).ok());
        auto first = leader_->shipRecords(follower_->nextLsn(), kNoLimit);
        ASSERT_TRUE(first.ok()) << first.status().message();
        ASSERT_TRUE(follower_->applyShipped(first.value().bytes).ok());
        for (std::uint64_t id = 1; id < 4; ++id) {
            ASSERT_TRUE(
                leader_->addUser(UserRow{id, "User " + std::to_string(id), 1990, 10000 + id, {}})
                    .ok());
        }
        auto shipped = leader_->shipRecords(follower_->nextLsn(), kNoLimit);
        ASSERT_TRUE(shipped.ok()) << shipped.status().message();
        shipped_ = shipped.value().bytes;
        auto records = splitShipped(shipped_);
        ASSERT_TRUE(records.ok()) << records.status().message();
        records_ = records.value();
        ASSERT_EQ(records_.size(), 3u);
        nextBefore_ = follower_->nextLsn();
        ASSERT_TRUE(fs::exists(followerPath_ + ".idx"));
    }

    // post: the follower took the bad batch with an error and nothing else:
    //       its next LSN, rows, index file and write acceptance are as
    //       before, and the leader's good batch then applies
    void expectRefusedUnchanged(const std::string& bad) {
        const Status refused = follower_->applyShipped(bad);
        EXPECT_FALSE(refused.ok());
        EXPECT_TRUE(follower_->writeRefusal().ok()) << follower_->writeRefusal().message();
        EXPECT_EQ(follower_->nextLsn(), nextBefore_);
        EXPECT_TRUE(fs::exists(followerPath_ + ".idx"));
        auto rows = follower_->readAll();
        ASSERT_TRUE(rows.ok()) << rows.status().message();
        EXPECT_EQ(rows.value().size(), 1u);
        const Status applied = follower_->applyShipped(shipped_);
        ASSERT_TRUE(applied.ok()) << applied.message();
        auto after = follower_->readAll();
        auto leaderRows = leader_->readAll();
        ASSERT_TRUE(after.ok() && leaderRows.ok());
        EXPECT_EQ(after.value(), leaderRows.value());
    }

    // post: shipped_ with one byte inside the images of record index flipped,
    //       so its CRC32 fails
    std::string withBadCrc(std::size_t index) const {
        std::string bad = shipped_;
        bad[records_[index].offset + 40] = static_cast<char>(bad[records_[index].offset + 40] ^ 1);
        return bad;
    }

    ScratchDir dir_;
    std::string followerPath_;
    std::unique_ptr<DurableStore> leader_;
    std::unique_ptr<DurableStore> follower_;
    std::string shipped_;
    std::vector<ShippedRecord> records_;
    Lsn nextBefore_ = 0;
};

TEST_F(ShippedCheck, BadCrcInFirstRecordLeavesStoreUnchanged) {
    expectRefusedUnchanged(withBadCrc(0));
}

TEST_F(ShippedCheck, BadCrcInLastRecordLeavesStoreUnchanged) {
    expectRefusedUnchanged(withBadCrc(2));
}

TEST_F(ShippedCheck, LsnGapLeavesStoreUnchanged) {
    const std::string gap =
        shipped_.substr(records_[0].offset, records_[0].length) +
        shipped_.substr(records_[2].offset, records_[2].length);
    expectRefusedUnchanged(gap);
}

TEST_F(ShippedCheck, BatchNotAtNextLsnLeavesStoreUnchanged) {
    expectRefusedUnchanged(shipped_.substr(records_[1].offset));
}

}  // namespace
