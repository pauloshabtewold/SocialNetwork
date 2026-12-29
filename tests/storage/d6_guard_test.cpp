#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

#include <unistd.h>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"
#include "index_test_support.h"

namespace {

using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::loadUsers;
using graphstore::storage::StatusCode;
using graphstore::storage::walPathFor;
using graphstore::test::TempDir;
using graphstore::test::durable::mustOpen;
using graphstore::test::index::idxPathOf;

constexpr std::size_t kCache = 16 * graphstore::storage::kPageSize;

// Removes every permission of dir for the test's life, so lstat of an entry
// in it fails with EACCES, and gives them back before TempDir removes it.
class LockedDir {
public:
    explicit LockedDir(std::filesystem::path dir) : dir_(std::move(dir)) {
        std::filesystem::create_directory(dir_);
        std::filesystem::permissions(dir_, std::filesystem::perms::none);
    }
    LockedDir(const LockedDir&) = delete;
    LockedDir& operator=(const LockedDir&) = delete;
    ~LockedDir() {
        std::error_code ignored;
        std::filesystem::permissions(dir_, std::filesystem::perms::owner_all, ignored);
    }

    const std::filesystem::path& path() const { return dir_; }

private:
    std::filesystem::path dir_;
};

// D6 row 2: a <path>.wal stat that fails with EACCES is an IoError naming the
// log, not "no log", so loadUsers never reads past a log it cannot see.
TEST(D6Guards, loadUsersReportsWalStatFailure) {
    if (::geteuid() == 0) {
        GTEST_SKIP() << "root ignores directory permissions";
    }
    TempDir dir;
    const LockedDir locked(dir.path() / "locked");
    const std::string path = (locked.path() / "store.db").string();
    auto loaded = loadUsers(path, kCache);
    ASSERT_FALSE(loaded.ok());
    EXPECT_EQ(loaded.status().code(), StatusCode::IoError) << loaded.status().message();
    EXPECT_NE(loaded.status().message().find(walPathFor(path) + ": cannot read file status: "),
              std::string::npos)
        << loaded.status().message();
}

// D6 row 3: a rebuilt index taller than indexMaxHeight is refused before it
// is written, with the same text as a published one, and no <path>.idx is
// left behind.
TEST(D6Guards, openRefusesTallRebuildWithoutPublishingIndex) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    {
        auto store = mustOpen(path, DurableOptions{});
        ASSERT_NE(store, nullptr);
        // A users leaf holds far fewer than 400 keys, so 400 users need a
        // tree of height 2.
        for (std::uint64_t id = 0; id < 400; ++id) {
            const auto added = store->addUser({id, "member " + std::to_string(id), 1990, 30000, {}});
            ASSERT_TRUE(added.ok()) << "addUser " << id << ": " << added.message();
        }
        const auto closed = store->close();
        ASSERT_TRUE(closed.ok()) << closed.message();
    }
    ASSERT_TRUE(std::filesystem::remove(idx));

    DurableOptions options;
    options.indexMaxHeight = 1;
    auto opened = DurableStore::open(path, options);
    ASSERT_FALSE(opened.ok());
    EXPECT_EQ(opened.status().code(), StatusCode::InvalidArgument) << opened.status().message();
    EXPECT_EQ(opened.status().message(),
              idx + ": the users index has height 2, above indexMaxHeight 1");
    EXPECT_FALSE(std::filesystem::exists(idx));
    EXPECT_FALSE(std::filesystem::exists(idx + ".tmp"));
}

}  // namespace
