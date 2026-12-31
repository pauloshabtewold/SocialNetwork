#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <utility>

#include "db/durable_network.h"
#include "db/transaction.h"
#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace {

namespace fs = std::filesystem;

using graphstore::DurableNetwork;
using graphstore::Transaction;
using graphstore::storage::DurableStore;
using graphstore::storage::kPageSize;
using graphstore::storage::kUserRecordFixedBytes;
using graphstore::storage::PageSpan;
using graphstore::storage::sealChecksum;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;

class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m11_followup_" + std::to_string(rng()));
        fs::create_directories(path_);
    }
    ~ScratchDir() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

void writeBytes(const std::string& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

constexpr const char* kMarkedName = "QQMARKEDQQ";
constexpr std::uint64_t kMarkedZip = 77777;

// A snapshot of a two-user store whose second user record carries id 7
// instead of its position 1, resealed so every page checksum matches: it
// passes the install's checks, replaces the data file and then fails the
// reopen, which needs ids 0..n-1, so the store is poisoned with the new file.
class BrokenGraph : public ::testing::Test {
protected:
    void SetUp() override {
        const std::string leaderPath = (dir_.path() / "leader.gsdb").string();
        auto opened = DurableStore::open(leaderPath);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        std::unique_ptr<DurableStore> leader = std::move(opened).value();
        ASSERT_TRUE(leader->addUser(UserRow{0, "Alpha", 1990, 10000, {}}).ok());
        ASSERT_TRUE(leader->addUser(UserRow{1, kMarkedName, 1999, kMarkedZip, {}}).ok());
        auto snapshot = leader->snapshotData();
        ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
        good_ = snapshot.value().bytes;
        nextLsn_ = snapshot.value().nextLsn;
        ASSERT_TRUE(leader->close().ok());

        bad_ = good_;
        const std::size_t name = bad_.find(kMarkedName);
        ASSERT_NE(name, std::string::npos);
        ASSERT_GE(name, kUserRecordFixedBytes);
        const std::size_t record = name - kUserRecordFixedBytes;
        // The record's zip field, little-endian at offset 16, confirms the
        // record start before its id at offset 0 is changed.
        std::uint64_t zip = 0;
        for (std::size_t i = 0; i < 8; ++i) {
            zip |= static_cast<std::uint64_t>(static_cast<unsigned char>(bad_[record + 16 + i]))
                   << (8 * i);
        }
        ASSERT_EQ(zip, kMarkedZip);
        bad_[record] = 7;
        const std::size_t page = record / kPageSize * kPageSize;
        sealChecksum(PageSpan(reinterpret_cast<std::byte*>(bad_.data() + page), kPageSize));

        followerPath_ = (dir_.path() / "follower.gsdb").string();
        snapshotPath_ = followerPath_ + ".repl-snapshot";
        auto follower = DurableNetwork::open(followerPath_);
        ASSERT_TRUE(follower.ok()) << follower.status().message();
        net_ = std::move(follower).value();
    }

    ScratchDir dir_;
    std::string good_;
    std::string bad_;
    graphstore::storage::Lsn nextLsn_ = 0;
    std::string followerPath_;
    std::string snapshotPath_;
    std::unique_ptr<DurableNetwork> net_;
};

// An install that fails after it replaced the data file leaves no stale
// graph behind: the handle answers with no users and refuses every later
// change, apply and commit until the store is reopened.
TEST_F(BrokenGraph, InstallFailedAfterReplaceRefusesUntilReopen) {
    writeBytes(snapshotPath_, bad_);
    const auto installed = net_->installSnapshot(snapshotPath_, nextLsn_);
    ASSERT_FALSE(installed.ok());
    EXPECT_EQ(installed.code(), StatusCode::Corruption) << installed.message();
    EXPECT_TRUE(contains(installed.message(), "reopen the store")) << installed.message();
    EXPECT_EQ(net_->numUsers(), 0u);

    Transaction txn = net_->begin();
    const auto committed = txn.commit();
    ASSERT_FALSE(committed.ok());
    EXPECT_EQ(committed.status().code(), StatusCode::Corruption);

    const auto added = net_->addUser("Late", 1991, 10001);
    ASSERT_FALSE(added.ok());
    EXPECT_TRUE(contains(added.status().message(), "reopen the store"))
        << added.status().message();

    writeBytes(snapshotPath_, good_);
    const auto again = net_->installSnapshot(snapshotPath_, nextLsn_);
    ASSERT_FALSE(again.ok());
    EXPECT_TRUE(contains(again.message(), "reopen the store")) << again.message();
}

// A good install on a fresh handle rebuilds the graph from the store's rows.
TEST_F(BrokenGraph, GoodInstallRebuildsGraph) {
    writeBytes(snapshotPath_, good_);
    const auto installed = net_->installSnapshot(snapshotPath_, nextLsn_);
    ASSERT_TRUE(installed.ok()) << installed.message();
    EXPECT_EQ(net_->numUsers(), 2u);
}

}  // namespace
