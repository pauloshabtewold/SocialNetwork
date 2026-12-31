#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>

#include "m11f_support.h"
#include "storage/durable_store.h"
#include "storage/user_store.h"

namespace {

namespace fs = std::filesystem;

using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::UserRow;
using graphstore::test::m11f::ScratchDir;

// The lock file is unlinked between the O_EXCL open that found it and the
// reopen, as another open removing an unused lock file would: the open
// starts over, creates the lock file and succeeds.
TEST(LockFileRetry, UnlinkBetweenTheTwoOpensIsRetried) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    const std::string lockPath = path + ".lock";
    {
        auto created = DurableStore::open(path);
        ASSERT_TRUE(created.ok()) << created.status().message();
        ASSERT_TRUE(created.value()->addUser(UserRow{0, "Ada", 1990, 10000, {}}).ok());
        ASSERT_TRUE(created.value()->close().ok());
    }
    if (!fs::exists(lockPath)) {
        std::ofstream(lockPath).flush();
    }
    ASSERT_TRUE(fs::exists(lockPath));

    int calls = 0;
    DurableOptions options;
    options.createIfMissing = false;
    options.betweenLockFileOpens = [&] {
        ++calls;
        if (calls == 1) {
            fs::remove(lockPath);
        }
    };
    auto opened = DurableStore::open(path, options);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    EXPECT_EQ(calls, 1);
    EXPECT_TRUE(fs::exists(lockPath));
    auto user = opened.value()->findUser(0);
    ASSERT_TRUE(user.ok()) << user.status().message();
    ASSERT_TRUE(user.value().has_value());
    EXPECT_EQ(user.value()->name, "Ada");
    EXPECT_TRUE(opened.value()->close().ok());
}

}  // namespace
