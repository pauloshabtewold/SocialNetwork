#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/status.h"

namespace {

using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::StatusCode;

namespace fs = std::filesystem;

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m9f_lock_test_" + std::to_string(rng()));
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

// The names of the entries of dir, sorted.
std::vector<std::string> entries(const fs::path& dir) {
    std::vector<std::string> names;
    for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
        names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

// An empty store at path, closed, with its .lock file removed.
void makeStore(const std::string& path) {
    auto made = DurableStore::open(path);
    ASSERT_TRUE(made.ok()) << made.status().message();
    ASSERT_TRUE(made.value()->close().ok());
    made.value().reset();
    fs::remove(path + ".lock");
}

void removeStoreFiles(const std::string& path) {
    fs::remove(path);
    fs::remove(path + ".wal");
    fs::remove(path + ".idx");
}

// A store removed after the check before the lock reaches the check under the
// flock: NotFound, and the lock file this open created is gone again.
TEST(LockPath, LateMissRemovesTheLockItCreated) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    makeStore(path);
    ASSERT_FALSE(fs::exists(path + ".lock"));

    DurableOptions options;
    options.createIfMissing = false;
    int calls = 0;
    options.afterLockFileOpen = [&] {
        ++calls;
        removeStoreFiles(path);
    };
    auto opened = DurableStore::open(path, options);
    ASSERT_FALSE(opened.ok());
    EXPECT_EQ(opened.status().code(), StatusCode::NotFound);
    EXPECT_EQ(opened.status().message(), path + ": no store at this path");
    EXPECT_EQ(calls, 1);
    EXPECT_TRUE(entries(dir.path()).empty());
}

// The same late miss with a lock file that was there before the call: the
// lock file stays, since it may guard another process's store.
TEST(LockPath, LateMissKeepsALockThatWasThere) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    makeStore(path);
    std::ofstream(path + ".lock").close();

    DurableOptions options;
    options.createIfMissing = false;
    options.afterLockFileOpen = [&] { removeStoreFiles(path); };
    auto opened = DurableStore::open(path, options);
    ASSERT_FALSE(opened.ok());
    EXPECT_EQ(opened.status().code(), StatusCode::NotFound);
    EXPECT_EQ(entries(dir.path()), (std::vector<std::string>{"store.gsdb.lock"}));
}

// The lock file is unlinked between this open's open and its flock, and a
// second handle locks a new file at the path. The flock on the unlinked file
// succeeds, so only the check that the path still names it keeps the two
// handles apart: the open starts over and finds the store held.
TEST(LockPath, ReplacedLockFileGivesNoSecondHolder) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    makeStore(path);

    std::unique_ptr<DurableStore> holder;
    DurableOptions options;
    options.createIfMissing = false;
    int calls = 0;
    options.afterLockFileOpen = [&] {
        if (++calls != 1) {
            return;
        }
        fs::remove(path + ".lock");
        auto other = DurableStore::open(path);
        ASSERT_TRUE(other.ok()) << other.status().message();
        holder = std::move(other).value();
    };
    auto opened = DurableStore::open(path, options);
    ASSERT_NE(holder, nullptr);
    ASSERT_FALSE(opened.ok());
    EXPECT_EQ(opened.status().code(), StatusCode::IoError);
    EXPECT_EQ(opened.status().message(), path + ": the store is open in another handle or process");
    EXPECT_EQ(calls, 2);
    EXPECT_TRUE(holder->close().ok());
}

// A lock file replaced by a new, unheld one in the same window: the open
// starts over on the new file and succeeds.
TEST(LockPath, ReplacedLockFileIsLockedOnRetry) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    makeStore(path);

    DurableOptions options;
    options.createIfMissing = false;
    int calls = 0;
    options.afterLockFileOpen = [&] {
        if (++calls != 1) {
            return;
        }
        fs::remove(path + ".lock");
        std::ofstream(path + ".lock").close();
    };
    auto opened = DurableStore::open(path, options);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    EXPECT_EQ(calls, 2);
    EXPECT_TRUE(opened.value()->close().ok());
}

}  // namespace
