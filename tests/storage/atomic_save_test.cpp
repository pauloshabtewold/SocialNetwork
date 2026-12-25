#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "storage/status.h"
#include "storage/user_store.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::loadUsers;
using graphstore::storage::saveUsers;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::test::TempDir;

constexpr std::size_t kDefaultCache = 64 * 4096;

std::vector<char> fileBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeBytes(const std::string& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

bool existsNoFollow(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::symlink_status(path, ec));
}

std::vector<UserRow> twoRows() {
    return {
        {0, "Old Ada", 1970, 11111, {1}},
        {1, "Old Bram", 1971, 22222, {0}},
    };
}

// users rows with seeded names, years and zips; each user is friends with its
// two ring neighbours, plus one seeded extra friendship per 10 users.
std::vector<UserRow> seededRows(std::uint32_t seed, std::size_t users, const std::string& tag) {
    std::mt19937 rng(seed);
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < users; ++id) {
        rows.push_back({id, tag + " " + std::to_string(id) + std::string(rng() % 30, 'n'),
                        1940 + rng() % 70, 10000 + rng() % 90000, {}});
    }
    for (std::uint64_t id = 0; id < users; ++id) {
        rows[id].friends.push_back((id + 1) % users);
        rows[id].friends.push_back((id + users - 1) % users);
    }
    for (std::size_t extra = 0; extra < users / 10; ++extra) {
        const std::uint64_t a = rng() % users;
        const std::uint64_t b = rng() % users;
        if (a != b) {
            rows[a].friends.push_back(b);
            rows[b].friends.push_back(a);
        }
    }
    return rows;
}

TEST(AtomicSave, M_001_S1_rzxd_saveOverExistingStoreMatchesFreshSaveAndLeavesNoTemp) {
    TempDir dir;
    const std::string path = (dir.path() / "users.gsdb").string();
    const std::string fresh = (dir.path() / "fresh.gsdb").string();
    const std::string oldLink = (dir.path() / "old-link.gsdb").string();
    const std::vector<UserRow> rows = seededRows(301, 300, "Row");

    const Status first = saveUsers(path, twoRows(), kDefaultCache);
    ASSERT_TRUE(first.ok()) << first.message();
    const std::vector<char> oldBytes = fileBytes(path);
    // A second name for the old file: a replace by rename leaves the old file
    // whole under it, while rewriting in place would change it.
    std::filesystem::create_hard_link(path, oldLink);

    const Status saved = saveUsers(path, rows, kDefaultCache);
    ASSERT_TRUE(saved.ok()) << saved.message();
    EXPECT_FALSE(existsNoFollow(path + ".tmp"));

    auto loaded = loadUsers(path, kDefaultCache);
    ASSERT_TRUE(loaded.ok()) << loaded.status().message();
    EXPECT_EQ(loaded.value().size(), 300u);
    EXPECT_EQ(loaded.value(), rows);

    const Status freshSaved = saveUsers(fresh, rows, kDefaultCache);
    ASSERT_TRUE(freshSaved.ok()) << freshSaved.message();
    EXPECT_EQ(fileBytes(path), fileBytes(fresh));
    EXPECT_EQ(fileBytes(oldLink), oldBytes);
}

TEST(AtomicSave, M_001_S2_rzxd_sigkillDuringSaveLeavesOldOrNewRows) {
    TempDir dir;
    const std::string path = (dir.path() / "users.gsdb").string();
    const std::vector<UserRow> rowsA = seededRows(11, 3000, "Alpha");
    const std::vector<UserRow> rowsB = seededRows(22, 3000, "Beta");
    ASSERT_NE(rowsA, rowsB);

    const Status initial = saveUsers(path, rowsA, kDefaultCache);
    ASSERT_TRUE(initial.ok()) << initial.message();

    std::mt19937 rng(2026);
    for (int round = 0; round < 20; ++round) {
        const auto delay = std::chrono::milliseconds(1 + rng() % 120);
        const pid_t child = ::fork();
        ASSERT_GE(child, 0) << "fork failed in round " << round;
        if (child == 0) {
            // Bounded so a child that is somehow never killed still ends.
            for (long i = 0; i < 1000000; ++i) {
                const Status status = saveUsers(path, (i % 2 == 0) ? rowsB : rowsA, kDefaultCache);
                if (!status.ok()) {
                    ::_exit(2);
                }
            }
            ::_exit(0);
        }
        std::this_thread::sleep_for(delay);
        ASSERT_EQ(::kill(child, SIGKILL), 0) << "round " << round;
        int waitStatus = 0;
        ASSERT_EQ(::waitpid(child, &waitStatus, 0), child) << "round " << round;
        ASSERT_TRUE(WIFSIGNALED(waitStatus) && WTERMSIG(waitStatus) == SIGKILL)
            << "round " << round << ": the child ended before the kill";

        auto loaded = loadUsers(path, kDefaultCache);
        ASSERT_TRUE(loaded.ok()) << "round " << round << ": " << loaded.status().message();
        const bool isA = loaded.value() == rowsA;
        const bool isB = loaded.value() == rowsB;
        ASSERT_TRUE(isA || isB) << "round " << round << ": the store holds neither row set";
    }
}

TEST(AtomicSave, M_001_S3_rzxd_staleGarbageTempAndSymlinkedTempAreReplaced) {
    TempDir dir;
    const std::vector<UserRow> rows = seededRows(33, 40, "Stale");

    const std::string garbagePath = (dir.path() / "garbage.gsdb").string();
    writeBytes(garbagePath + ".tmp", std::string(5000, '\x5a'));
    const Status garbageSaved = saveUsers(garbagePath, rows, kDefaultCache);
    ASSERT_TRUE(garbageSaved.ok()) << garbageSaved.message();
    EXPECT_FALSE(existsNoFollow(garbagePath + ".tmp"));
    auto garbageLoaded = loadUsers(garbagePath, kDefaultCache);
    ASSERT_TRUE(garbageLoaded.ok()) << garbageLoaded.status().message();
    EXPECT_EQ(garbageLoaded.value(), rows);

    const std::string linkedPath = (dir.path() / "linked.gsdb").string();
    const std::string outside = (dir.path() / "outside.bin").string();
    const std::string outsideBytes = "outside file that a save must never touch\n";
    writeBytes(outside, outsideBytes);
    std::filesystem::create_symlink(outside, linkedPath + ".tmp");
    const Status linkedSaved = saveUsers(linkedPath, rows, kDefaultCache);
    ASSERT_TRUE(linkedSaved.ok()) << linkedSaved.message();
    EXPECT_FALSE(existsNoFollow(linkedPath + ".tmp"));
    EXPECT_FALSE(std::filesystem::is_symlink(linkedPath));
    const std::vector<char> after = fileBytes(outside);
    EXPECT_EQ(std::string(after.begin(), after.end()), outsideBytes);
    auto linkedLoaded = loadUsers(linkedPath, kDefaultCache);
    ASSERT_TRUE(linkedLoaded.ok()) << linkedLoaded.status().message();
    EXPECT_EQ(linkedLoaded.value(), rows);
}

TEST(AtomicSave, M_001_S4_rzxd_existingWalSidecarIsInvalidArgumentAndStoreUnchanged) {
    TempDir dir;
    const std::string path = (dir.path() / "users.gsdb").string();
    const Status first = saveUsers(path, twoRows(), kDefaultCache);
    ASSERT_TRUE(first.ok()) << first.message();
    const std::vector<char> before = fileBytes(path);
    writeBytes(path + ".wal", std::string(40, '\x01'));

    const Status saved = saveUsers(path, seededRows(44, 20, "New"), kDefaultCache);
    EXPECT_EQ(saved.code(), StatusCode::InvalidArgument);
    EXPECT_TRUE(contains(saved.message(), path + ".wal")) << saved.message();
    EXPECT_EQ(fileBytes(path), before);
}

TEST(AtomicSave, M_001_S5_rzxd_tempPathIsNonEmptyDirectoryIsIoErrorAndStoreUnchanged) {
    TempDir dir;
    const std::string path = (dir.path() / "users.gsdb").string();
    const Status first = saveUsers(path, twoRows(), kDefaultCache);
    ASSERT_TRUE(first.ok()) << first.message();
    const std::vector<char> before = fileBytes(path);
    std::filesystem::create_directory(path + ".tmp");
    writeBytes(path + ".tmp/keep.txt", "keep");

    const Status saved = saveUsers(path, seededRows(55, 20, "New"), kDefaultCache);
    EXPECT_EQ(saved.code(), StatusCode::IoError);
    EXPECT_TRUE(contains(saved.message(), path + ".tmp")) << saved.message();
    EXPECT_EQ(fileBytes(path), before);
}

}  // namespace
