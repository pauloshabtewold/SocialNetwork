#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <new>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <unistd.h>

#include "bench_data.h"
#include "storage/buffer_pool.h"
#include "storage/disk_manager.h"
#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"

// Global operator new and delete replaced for this executable only, counting
// operator new calls made on the calling thread.
namespace {
thread_local std::size_t gNewCalls = 0;

void* countedAlloc(std::size_t size) {
    ++gNewCalls;
    void* p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) {
        throw std::bad_alloc();
    }
    return p;
}
}  // namespace

void* operator new(std::size_t size) {
    return countedAlloc(size);
}
void* operator new[](std::size_t size) {
    return countedAlloc(size);
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    ++gNewCalls;
    return std::malloc(size == 0 ? 1 : size);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    ++gNewCalls;
    return std::malloc(size == 0 ? 1 : size);
}
void operator delete(void* p) noexcept {
    std::free(p);
}
void operator delete[](void* p) noexcept {
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::size_t) noexcept {
    std::free(p);
}
void operator delete(void* p, const std::nothrow_t&) noexcept {
    std::free(p);
}
void operator delete[](void* p, const std::nothrow_t&) noexcept {
    std::free(p);
}

namespace {

using graphstore::storage::BufferPool;
using graphstore::storage::DiskManager;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::kPageSize;
using graphstore::storage::UserRow;

constexpr std::uint64_t kUsers = 200;
constexpr std::uint64_t kMeasured = 0;
constexpr std::size_t kPoolPages = 512;

// A temp directory removed with its contents on destruction.
class ScratchDir {
public:
    ScratchDir() {
        std::string pattern =
            (std::filesystem::temp_directory_path() / "graphstore_alloc_XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) {
            ADD_FAILURE() << "mkdtemp failed";
        }
        path_ = pattern;
    }
    ~ScratchDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

// 200 users from benchdata::makeUsers; every user i is a friend of i + 1 and
// i + 7 (mod 200), and user 0 also of 20..31, so user 0 has exactly 16 friends.
std::vector<UserRow> seededRows() {
    std::mt19937_64 rng(20261228);
    std::vector<UserRow> rows = graphstore::benchdata::makeUsers(rng, kUsers);
    auto link = [&](std::uint64_t a, std::uint64_t b) {
        rows[a].friends.push_back(b);
        rows[b].friends.push_back(a);
    };
    for (std::uint64_t i = 0; i < kUsers; ++i) {
        link(i, (i + 1) % kUsers);
        link(i, (i + 7) % kUsers);
    }
    for (std::uint64_t f = 20; f <= 31; ++f) {
        link(kMeasured, f);
    }
    return rows;
}

DurableOptions wholeStoreInPools() {
    DurableOptions options;
    options.cacheBytes = kPoolPages * kPageSize;
    options.indexCacheBytes = kPoolPages * kPageSize;
    return options;
}

// M-002-S2-pnvy
TEST(M7_Alloc, M_002_S2_pnvy_warmIndexLookupsAndPoolHitsStayWithinAllocationBounds) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();
    const std::vector<UserRow> rows = seededRows();
    for (const UserRow& row : rows) {
        ASSERT_LE(row.name.size(), 15u)
            << "user " << row.id << ": a name above 15 bytes leaves the small-string buffer";
    }
    ASSERT_EQ(rows[kMeasured].friends.size(), 16u);
    {
        auto created = DurableStore::open(path);
        ASSERT_TRUE(created.ok()) << created.status().message();
        ASSERT_TRUE(created.value()->replaceAll(rows).ok());
        ASSERT_TRUE(created.value()->close().ok());
    }

    auto opened = DurableStore::open(path, wholeStoreInPools());
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DurableStore& store = *opened.value();

    // Warm pass: every page the measured calls read becomes resident.
    for (std::uint64_t id = 0; id < kUsers; ++id) {
        ASSERT_TRUE(store.findUser(id).ok());
        ASSERT_TRUE(store.friendsOf(id).ok());
        ASSERT_TRUE(store.isFriend(id, (id + 1) % kUsers).ok());
    }

    gNewCalls = 0;
    auto friendOf = store.isFriend(kMeasured, 25);
    const std::size_t isFriendCalls = gNewCalls;
    ASSERT_TRUE(friendOf.ok()) << friendOf.status().message();
    EXPECT_TRUE(friendOf.value());
    EXPECT_EQ(isFriendCalls, 0u) << "isFriend admits no allocation";

    gNewCalls = 0;
    auto notFriend = store.isFriend(kMeasured, 100);
    const std::size_t isNotFriendCalls = gNewCalls;
    ASSERT_TRUE(notFriend.ok()) << notFriend.status().message();
    EXPECT_FALSE(notFriend.value());
    EXPECT_EQ(isNotFriendCalls, 0u) << "isFriend admits no allocation";

    {
        gNewCalls = 0;
        auto user = store.findUser(kMeasured);
        const std::size_t findUserCalls = gNewCalls;
        ASSERT_TRUE(user.ok()) << user.status().message();
        ASSERT_TRUE(user.value().has_value());
        EXPECT_EQ(user.value()->name, "user 0");
        EXPECT_LE(findUserCalls, 1u)
            << "findUser admits one allocation: the IndexValue copy BTree::find returns";
    }

    {
        gNewCalls = 0;
        auto friends = store.friendsOf(kMeasured);
        const std::size_t friendsOfCalls = gNewCalls;
        ASSERT_TRUE(friends.ok()) << friends.status().message();
        const std::vector<std::uint64_t> expected{1,  7,  20, 21, 22, 23, 24,  25,
                                                  26, 27, 28, 29, 30, 31, 193, 199};
        EXPECT_EQ(friends.value(), expected);
        EXPECT_LE(friendsOfCalls, 1u)
            << "friendsOf admits one allocation: the result vector reserved for 16 entries";
    }
    ASSERT_TRUE(store.close().ok());

    // A pool of the data file: one warm fetch, then a hit plus guard release.
    auto disk = DiskManager::openReadOnly(path);
    ASSERT_TRUE(disk.ok()) << disk.status().message();
    BufferPool pool(disk.value(), 16 * kPageSize);
    {
        auto warm = pool.fetchPage(1);
        ASSERT_TRUE(warm.ok()) << warm.status().message();
    }
    const std::uint64_t hitsBefore = pool.stats().hits;
    gNewCalls = 0;
    {
        auto hit = pool.fetchPage(1);
        ASSERT_TRUE(hit.ok()) << hit.status().message();
        hit.value().release();
    }
    const std::size_t hitCalls = gNewCalls;
    EXPECT_EQ(pool.stats().hits, hitsBefore + 1);
    EXPECT_EQ(hitCalls, 0u)
        << "a BufferPool fetchPage hit plus guard release admits no allocation";
}

}  // namespace
