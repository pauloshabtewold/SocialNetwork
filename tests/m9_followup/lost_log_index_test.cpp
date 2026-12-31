#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"

namespace {

using graphstore::storage::DurableStore;
using graphstore::storage::kPageSize;
using graphstore::storage::UserRow;

namespace fs = std::filesystem;
using Bytes = std::vector<char>;

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m9f_lost_log_" + std::to_string(rng()));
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

Bytes fileBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeFileBytes(const std::string& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::unique_ptr<DurableStore> mustOpen(const std::string& path) {
    auto opened = DurableStore::open(path);
    if (!opened.ok()) {
        ADD_FAILURE() << "DurableStore::open(" << path << "): " << opened.status().message();
        return nullptr;
    }
    return std::move(opened).value();
}

UserRow user(std::uint64_t id) {
    return UserRow{id, "User " + std::to_string(id), 1980 + id, 10000 + id, {}};
}

// The data file and index meta page of a store with three users, with the
// index tree pages of the same store after three more users and the log
// removed: the meta still binds the index to the data file, but its tree
// pages carry LSNs above every data page and name users the data file lacks,
// as when index pages were evicted after the last data flush and the log was
// then lost. The open that recreates the log rebuilds the index from the
// records instead of using it, so every user lookup through the index
// agrees with the records and the next writes reopen cleanly.
TEST(LostLog, IndexRebuiltWhenTheLogIsRecreated) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    const std::string wal = path + ".wal";
    const std::string idx = path + ".idx";
    Bytes oldData;
    Bytes oldIndex;
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        for (std::uint64_t id = 0; id < 3; ++id) {
            ASSERT_TRUE(store->addUser(user(id)).ok());
        }
        ASSERT_TRUE(store->close().ok());
    }
    oldData = fileBytes(path);
    oldIndex = fileBytes(idx);
    ASSERT_GE(oldIndex.size(), kPageSize);
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        for (std::uint64_t id = 3; id < 6; ++id) {
            ASSERT_TRUE(store->addUser(user(id)).ok());
        }
        ASSERT_TRUE(store->close().ok());
    }
    Bytes newIndex = fileBytes(idx);
    ASSERT_GE(newIndex.size(), oldIndex.size());
    std::copy(oldIndex.begin(), oldIndex.begin() + kPageSize, newIndex.begin());
    writeFileBytes(path, oldData);
    writeFileBytes(idx, newIndex);
    fs::remove(wal);

    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        EXPECT_EQ(store->lastRecovery().indexRebuilt, 1u);
        EXPECT_EQ(store->userCount(), 3u);
        const auto verified = store->verifyIndex();
        EXPECT_TRUE(verified.ok()) << verified.message();
        for (std::uint64_t id = 0; id < 6; ++id) {
            auto found = store->findUser(id);
            ASSERT_TRUE(found.ok()) << found.status().message();
            EXPECT_EQ(found.value().has_value(), id < 3) << "user " << id;
        }
        ASSERT_TRUE(store->addUser(user(3)).ok());
        ASSERT_TRUE(store->addFriendship(0, 3).ok());
        ASSERT_TRUE(store->close().ok());
    }
    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    EXPECT_EQ(store->lastRecovery().indexRebuilt, 0u);
    EXPECT_EQ(store->userCount(), 4u);
    const auto verified = store->verifyIndex();
    EXPECT_TRUE(verified.ok()) << verified.message();
    auto friends = store->friendsOf(3);
    ASSERT_TRUE(friends.ok()) << friends.status().message();
    EXPECT_EQ(friends.value(), std::vector<std::uint64_t>{0});
}

}  // namespace
