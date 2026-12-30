#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

#include "db/durable_network.h"
#include "db/transaction.h"
#include "m10_support.h"
#include "storage/status.h"
#include "storage/wal.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::Transaction;
using graphstore::storage::StatusCode;
using graphstore::storage::walPathFor;
using graphstore::test::m10::ScratchDir;

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::unique_ptr<DurableNetwork> mustOpen(const std::string& path) {
    auto opened = DurableNetwork::open(path);
    if (!opened.ok()) {
        ADD_FAILURE() << "DurableNetwork::open(" << path << "): " << opened.status().message();
        return nullptr;
    }
    return std::move(opened).value();
}

bool friends(DurableNetwork& net, std::size_t a, std::size_t b) {
    auto found = net.isFriend(a, b);
    if (!found.ok()) {
        ADD_FAILURE() << "isFriend(" << a << ", " << b << "): " << found.status().message();
        return false;
    }
    return found.value();
}

// A store of two users, Ann Lee (id 0) and Bo Rand (id 1), with no
// friendship; walBytes() is the size of its log file, which grows by a whole
// record for every change written.
class TxnNetwork : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = (dir_.path() / "store.gsdb").string();
        net_ = mustOpen(path_);
        ASSERT_NE(net_, nullptr);
        ASSERT_TRUE(net_->addUser("Ann Lee", 1990, 12345).ok());
        ASSERT_TRUE(net_->addUser("Bo Rand", 1985, 54321).ok());
    }

    std::uintmax_t walBytes() const { return std::filesystem::file_size(walPathFor(path_)); }

    ScratchDir dir_;
    std::string path_;
    std::unique_ptr<DurableNetwork> net_;
};

// M-002-S1-dpvz normal: begin, two addUser and one addFriendship between
// them, then commit reports 3 changes, and a reopened store holds both users
// and the friendship.
TEST_F(TxnNetwork, CommitThreeChangesSurvivesReopen_M_002_S1_dpvz) {
    Transaction txn = net_->begin();
    auto cy = txn.addUser("Cy Dove", 1991, 11111);
    ASSERT_TRUE(cy.ok()) << cy.status().message();
    EXPECT_EQ(cy.value(), 2u);
    auto di = txn.addUser("Di Erk", 1992, 22222);
    ASSERT_TRUE(di.ok()) << di.status().message();
    EXPECT_EQ(di.value(), 3u);
    const auto linked = txn.addFriendship(2, 3);
    ASSERT_TRUE(linked.ok()) << linked.message();
    EXPECT_EQ(txn.changeCount(), 3u);
    EXPECT_EQ(net_->numUsers(), 2u) << "queued changes are not committed state";

    auto committed = txn.commit();
    ASSERT_TRUE(committed.ok()) << committed.status().message();
    EXPECT_EQ(committed.value(), 3u);
    EXPECT_EQ(net_->numUsers(), 4u);
    EXPECT_TRUE(friends(*net_, 2, 3));

    // Dropped without close: the destructor writes nothing, as after a crash.
    net_.reset();
    net_ = mustOpen(path_);
    ASSERT_NE(net_, nullptr);
    EXPECT_EQ(net_->numUsers(), 4u);
    EXPECT_EQ(net_->network().getUser(2)->getName(), "Cy Dove");
    EXPECT_EQ(net_->network().getUser(3)->getName(), "Di Erk");
    EXPECT_EQ(net_->network().getUser(3)->getYear(), 1992u);
    EXPECT_TRUE(friends(*net_, 2, 3));
    EXPECT_TRUE(friends(*net_, 3, 2));
    EXPECT_FALSE(friends(*net_, 0, 1));
}

// M-002-S7-dpvz edge: rollback leaves numUsers and the log unchanged, and
// the closed transaction refuses later calls.
TEST_F(TxnNetwork, RollbackLeavesStoreUnchanged_M_002_S7_dpvz) {
    const std::uintmax_t before = walBytes();
    Transaction txn = net_->begin();
    ASSERT_TRUE(txn.addUser("Cy Dove", 1991, 11111).ok());
    ASSERT_TRUE(txn.addFriendship(0, 1).ok());
    EXPECT_EQ(txn.changeCount(), 2u);
    const auto rolled = txn.rollback();
    ASSERT_TRUE(rolled.ok()) << rolled.message();
    EXPECT_EQ(net_->numUsers(), 2u);
    EXPECT_FALSE(friends(*net_, 0, 1));
    EXPECT_EQ(walBytes(), before);

    auto late = txn.commit();
    ASSERT_FALSE(late.ok());
    EXPECT_EQ(late.status().code(), StatusCode::InvalidArgument);
    EXPECT_TRUE(contains(late.status().message(), "the transaction is closed"))
        << late.status().message();
    EXPECT_EQ(walBytes(), before);

    net_.reset();
    net_ = mustOpen(path_);
    ASSERT_NE(net_, nullptr);
    EXPECT_EQ(net_->numUsers(), 2u);
}

// M-002-S7-dpvz edge: a Transaction destroyed with queued changes leaves
// numUsers and the log unchanged.
TEST_F(TxnNetwork, DestroyedOpenTransactionWritesNothing_M_002_S7_dpvz) {
    const std::uintmax_t before = walBytes();
    {
        Transaction txn = net_->begin();
        ASSERT_TRUE(txn.addUser("Cy Dove", 1991, 11111).ok());
        ASSERT_TRUE(txn.addFriendship(0, 1).ok());
        EXPECT_EQ(txn.changeCount(), 2u);
    }
    EXPECT_EQ(net_->numUsers(), 2u);
    EXPECT_FALSE(friends(*net_, 0, 1));
    EXPECT_EQ(walBytes(), before);
    // The network takes changes again after the drop.
    auto added = net_->addUser("Di Erk", 1992, 22222);
    ASSERT_TRUE(added.ok()) << added.status().message();
    EXPECT_EQ(added.value(), 2u);
}

// M-002-S7-dpvz edge: an empty transaction commits 0 changes and appends no
// record.
TEST_F(TxnNetwork, EmptyCommitWritesNothing_M_002_S7_dpvz) {
    const std::uintmax_t before = walBytes();
    Transaction txn = net_->begin();
    EXPECT_EQ(txn.changeCount(), 0u);
    auto committed = txn.commit();
    ASSERT_TRUE(committed.ok()) << committed.status().message();
    EXPECT_EQ(committed.value(), 0u);
    EXPECT_EQ(net_->numUsers(), 2u);
    EXPECT_EQ(walBytes(), before);
}

// M-002-S8-dpvz error: a direct addFriendship committed after the
// transaction's begin makes its commit Conflict, and none of its changes is
// written.
TEST_F(TxnNetwork, CommitAfterAnotherChangeIsConflict_M_002_S8_dpvz) {
    Transaction txn = net_->begin();
    auto cy = txn.addUser("Cy Dove", 1991, 11111);
    ASSERT_TRUE(cy.ok()) << cy.status().message();
    ASSERT_TRUE(txn.addFriendship(0, cy.value()).ok());

    const auto direct = net_->addFriendship(0, 1);
    ASSERT_TRUE(direct.ok()) << direct.message();
    const std::uintmax_t afterDirect = walBytes();

    auto committed = txn.commit();
    ASSERT_FALSE(committed.ok());
    EXPECT_EQ(committed.status().code(), StatusCode::Conflict);
    EXPECT_TRUE(contains(committed.status().message(), path_)) << committed.status().message();
    EXPECT_TRUE(contains(committed.status().message(), "another change committed after begin"))
        << committed.status().message();
    EXPECT_EQ(net_->numUsers(), 2u);
    EXPECT_EQ(walBytes(), afterDirect);
    EXPECT_TRUE(friends(*net_, 0, 1));

    net_.reset();
    net_ = mustOpen(path_);
    ASSERT_NE(net_, nullptr);
    EXPECT_EQ(net_->numUsers(), 2u);
    EXPECT_TRUE(friends(*net_, 0, 1));
}

}  // namespace
