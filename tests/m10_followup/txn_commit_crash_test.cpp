#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace {

namespace fs = std::filesystem;

using graphstore::storage::BatchOp;
using graphstore::storage::CrashPoint;
using graphstore::storage::crashPointName;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m10f_commit_" + std::to_string(rng()));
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

// A name long enough that two user records never share a page, so each user
// of a batch writes a page of its own and the batch spans several records.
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

// A store with two users takes a batch of 55 page-sized users and a
// friendship between two of them, stopped at point after the closing record
// is written. applyBatch returns IoError, yet the reopened store holds every
// op of the group and cut none of it: an IoError from commit can still mean
// committed.
void expectCommittedAfterReopen(CrashPoint point) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    const UserRow first{0, "Ann Lee", 1990, 12345, {}};
    const UserRow second{1, "Bo Rand", 1985, 54321, {}};
    std::vector<BatchOp> ops;
    std::vector<UserRow> added;
    for (std::uint64_t id = 2; id < 57; ++id) {
        added.push_back(UserRow{id, pageSizedName(id), 1990, 12345, {}});
        ops.push_back(BatchOp{BatchOp::AddUser, added.back(), 0, 0});
    }
    ops.push_back(BatchOp{BatchOp::AddFriendship, {}, 2, 56});

    // The same batch on an identical store without a crash point spans more
    // than one record, so the crash points sit after a multi-record group.
    {
        auto control = mustOpen((dir.path() / "control.gsdb").string());
        ASSERT_NE(control, nullptr);
        ASSERT_TRUE(control->addUser(first).ok());
        ASSERT_TRUE(control->addUser(second).ok());
        const Status applied = control->applyBatch(ops);
        ASSERT_TRUE(applied.ok()) << applied.message();
        ASSERT_GE(control->lastBatch().records, 2u);
    }

    {
        DurableOptions options;
        options.crashPoint = point;
        auto store = mustOpen(path, options);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->addUser(first).ok());
        ASSERT_TRUE(store->addUser(second).ok());
        const Status applied = store->applyBatch(ops);
        ASSERT_FALSE(applied.ok());
        EXPECT_EQ(applied.code(), StatusCode::IoError);
        EXPECT_NE(applied.message().find("simulated crash at " +
                                         std::string(crashPointName(point))),
                  std::string::npos)
            << applied.message();
    }

    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    EXPECT_EQ(store->lastRecovery().groupRecordsCut, 0u);
    EXPECT_EQ(store->userCount(), 57u);
    auto rows = store->readAll();
    ASSERT_TRUE(rows.ok()) << rows.status().message();
    ASSERT_EQ(rows.value().size(), 57u);
    EXPECT_EQ(rows.value()[0].name, first.name);
    EXPECT_EQ(rows.value()[1].name, second.name);
    for (std::size_t i = 0; i < added.size(); ++i) {
        EXPECT_EQ(rows.value()[i + 2].id, added[i].id);
        EXPECT_EQ(rows.value()[i + 2].name, added[i].name);
    }
    auto friends2 = store->friendsOf(2);
    ASSERT_TRUE(friends2.ok()) << friends2.status().message();
    EXPECT_EQ(friends2.value(), std::vector<std::uint64_t>{56});
    auto friends56 = store->friendsOf(56);
    ASSERT_TRUE(friends56.ok()) << friends56.status().message();
    EXPECT_EQ(friends56.value(), std::vector<std::uint64_t>{2});
}

TEST(TxnCommitCrash, AfterLastRecordWriteCommittedAfterReopen) {
    expectCommittedAfterReopen(CrashPoint::TxnAfterLastRecordWrite);
}

TEST(TxnCommitCrash, AfterCommitSyncCommittedAfterReopen) {
    expectCommittedAfterReopen(CrashPoint::TxnAfterCommitSync);
}

}  // namespace
