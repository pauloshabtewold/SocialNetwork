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

#include "db/durable_network.h"
#include "db/transaction.h"
#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace {

namespace fs = std::filesystem;

using graphstore::DurableNetwork;
using graphstore::Transaction;
using graphstore::storage::DurableStore;
using graphstore::storage::Status;
using graphstore::storage::UserRow;

class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m10_followup_" + std::to_string(rng()));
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

// Users 0..5: 0 lists 1 but 1 does not list 0, 3 lists 2 but 2 does not list
// 3, and 4 and 5 list each other; the rows graphstore load can store.
std::vector<UserRow> oneDirectionRows() {
    return {
        {0, "Ann Lee", 1990, 12345, {1}}, {1, "Bo Rand", 1985, 54321, {}},
        {2, "Cy Dove", 1991, 11111, {}},  {3, "Di Erk", 1992, 22222, {2}},
        {4, "Ed Fay", 1993, 33333, {5}},  {5, "Flo Gil", 1994, 44444, {4}},
    };
}

enum class Change { Add, Remove };

struct Outcome {
    bool ok = false;
    int code = 0;
    std::string message;
};

// The message with the store path replaced by <path>, so outcomes of two
// stores at different paths compare equal.
Outcome outcomeOf(const Status& status, const std::string& path) {
    std::string message = status.message();
    for (std::size_t at = message.find(path); at != std::string::npos;
         at = message.find(path, at)) {
        message.replace(at, path.size(), "<path>");
    }
    return {status.ok(), static_cast<int>(status.code()), message};
}

// Two stores with the same one-direction rows: direct_ takes changes as
// direct DurableNetwork calls, queued_ through a Transaction.
class OneDirection : public ::testing::Test {
protected:
    void SetUp() override {
        directPath_ = makeStore("direct");
        queuedPath_ = makeStore("queued");
        direct_ = openNetwork(directPath_);
        queued_ = openNetwork(queuedPath_);
        ASSERT_NE(direct_, nullptr);
        ASSERT_NE(queued_, nullptr);
    }

    std::string makeStore(const std::string& sub) {
        const fs::path dir = dir_.path() / sub;
        fs::create_directories(dir);
        const std::string path = (dir / "store.gsdb").string();
        auto opened = DurableStore::open(path);
        if (!opened.ok()) {
            ADD_FAILURE() << "DurableStore::open(" << path << "): " << opened.status().message();
            return path;
        }
        const Status replaced = opened.value()->replaceAll(oneDirectionRows());
        EXPECT_TRUE(replaced.ok()) << replaced.message();
        const Status closed = opened.value()->close();
        EXPECT_TRUE(closed.ok()) << closed.message();
        return path;
    }

    static std::unique_ptr<DurableNetwork> openNetwork(const std::string& path) {
        auto opened = DurableNetwork::open(path);
        if (!opened.ok()) {
            ADD_FAILURE() << "DurableNetwork::open(" << path << "): " << opened.status().message();
            return nullptr;
        }
        return std::move(opened).value();
    }

    // post: the direct outcome and the queued one of change a-b; a queued
    //       change that is accepted is committed
    std::pair<Outcome, Outcome> apply(Change change, std::size_t a, std::size_t b) {
        const Status direct = change == Change::Add ? direct_->addFriendship(a, b)
                                                    : direct_->removeFriendship(a, b);
        Transaction txn = queued_->begin();
        Status queued = change == Change::Add ? txn.addFriendship(a, b)
                                              : txn.removeFriendship(a, b);
        if (queued.ok()) {
            auto committed = txn.commit();
            queued = committed.ok() ? Status::okStatus() : committed.status();
        } else {
            EXPECT_TRUE(txn.rollback().ok());
        }
        return {outcomeOf(direct, directPath_), outcomeOf(queued, queuedPath_)};
    }

    // post: every user's friend list from both stores, in store order
    void expectSameFriends(const std::string& when) {
        for (std::size_t id = 0; id < oneDirectionRows().size(); ++id) {
            auto direct = direct_->friendsOf(id);
            auto queued = queued_->friendsOf(id);
            ASSERT_TRUE(direct.ok()) << direct.status().message();
            ASSERT_TRUE(queued.ok()) << queued.status().message();
            EXPECT_EQ(queued.value(), direct.value()) << when << ": friends of user " << id;
        }
    }

    void expectSame(Change change, std::size_t a, std::size_t b, bool wantOk) {
        const auto [direct, queued] = apply(change, a, b);
        const std::string what = std::string(change == Change::Add ? "add" : "remove") +
                                 " " + std::to_string(a) + "-" + std::to_string(b);
        EXPECT_EQ(direct.ok, wantOk) << what << " direct: " << direct.message;
        EXPECT_EQ(queued.ok, direct.ok) << what << " queued: " << queued.message;
        EXPECT_EQ(queued.code, direct.code) << what;
        EXPECT_EQ(queued.message, direct.message) << what;
        expectSameFriends(what);
    }

    void expectSameAfterReopen() {
        ASSERT_TRUE(direct_->close().ok());
        ASSERT_TRUE(queued_->close().ok());
        direct_ = openNetwork(directPath_);
        queued_ = openNetwork(queuedPath_);
        ASSERT_NE(direct_, nullptr);
        ASSERT_NE(queued_, nullptr);
        expectSameFriends("after reopen");
    }

    ScratchDir dir_;
    std::string directPath_;
    std::string queuedPath_;
    std::unique_ptr<DurableNetwork> direct_;
    std::unique_ptr<DurableNetwork> queued_;
};

// a lists b only: add-friend a b is accepted and adds the missing direction.
TEST_F(OneDirection, AddWhenOnlyFirstListsSecondMatchesDirect) {
    expectSame(Change::Add, 0, 1, true);
    expectSameAfterReopen();
}

// b lists a only: add-friend a b is accepted and adds the missing direction.
TEST_F(OneDirection, AddWhenOnlySecondListsFirstMatchesDirect) {
    expectSame(Change::Add, 2, 3, true);
    expectSameAfterReopen();
}

// b lists a only: remove-friend a b is accepted and removes that direction.
TEST_F(OneDirection, RemoveWhenOnlySecondListsFirstMatchesDirect) {
    expectSame(Change::Remove, 2, 3, true);
    expectSameAfterReopen();
}

// a lists b only: remove-friend a b is accepted and removes that direction.
TEST_F(OneDirection, RemoveWhenOnlyFirstListsSecondMatchesDirect) {
    expectSame(Change::Remove, 0, 1, true);
    expectSameAfterReopen();
}

// Both directions stored: add-friend is refused with the direct message.
TEST_F(OneDirection, AddWhenBothListedRefusedLikeDirect) {
    expectSame(Change::Add, 4, 5, false);
}

// Neither direction stored: remove-friend is refused with the direct message.
TEST_F(OneDirection, RemoveWhenNeitherListedRefusedLikeDirect) {
    expectSame(Change::Remove, 1, 2, false);
}

// Inside one transaction, a queued add of a one-direction pair makes it whole,
// so a second queued add of the pair is refused as the direct call would
// refuse it after the first.
TEST_F(OneDirection, SecondQueuedAddRefusedLikeDirect) {
    const Status firstDirect = direct_->addFriendship(0, 1);
    ASSERT_TRUE(firstDirect.ok()) << firstDirect.message();
    const Status secondDirect = direct_->addFriendship(1, 0);
    Transaction txn = queued_->begin();
    const Status firstQueued = txn.addFriendship(0, 1);
    ASSERT_TRUE(firstQueued.ok()) << firstQueued.message();
    const Status secondQueued = txn.addFriendship(1, 0);
    const Outcome direct = outcomeOf(secondDirect, directPath_);
    const Outcome queued = outcomeOf(secondQueued, queuedPath_);
    EXPECT_FALSE(direct.ok);
    EXPECT_EQ(queued.ok, direct.ok) << queued.message;
    EXPECT_EQ(queued.code, direct.code);
    EXPECT_EQ(queued.message, direct.message);
    EXPECT_TRUE(txn.rollback().ok());
}

}  // namespace
