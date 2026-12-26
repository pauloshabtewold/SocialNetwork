#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"

namespace {

using graphstore::storage::CrashPoint;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::test::TempDir;
using graphstore::test::durable::Model;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::namesCrash;
using graphstore::test::durable::normalized;
using graphstore::test::durable::readNormalized;
using Clock = std::chrono::steady_clock;

constexpr auto kDeadline = std::chrono::seconds(10);

UserRow member(std::uint64_t id) {
    return {id, "user " + std::to_string(id), 1950 + id % 50, 10000 + id, {}};
}

// N rows named prefix + id where row i is friends with i-1 and i+1 mod N.
std::vector<UserRow> ringRows(std::uint64_t count, const std::string& prefix) {
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < count; ++id) {
        rows.push_back({id, prefix + std::to_string(id), 1960 + id % 40, 20000 + id,
                        {(id + 1) % count, (id + count - 1) % count}});
    }
    return normalized(std::move(rows));
}

template <typename Done>
bool waitUntil(Clock::time_point deadline, Done done) {
    while (!done()) {
        if (Clock::now() >= deadline) {
            return done();
        }
        std::this_thread::yield();
    }
    return true;
}

// Empty when rows hold ids 0..n-1 in order with symmetric friend lists,
// otherwise the first problem found.
std::string checkShape(const std::vector<UserRow>& rows) {
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].id != i) {
            return "row " + std::to_string(i) + " holds id " + std::to_string(rows[i].id);
        }
    }
    for (const UserRow& row : rows) {
        for (std::uint64_t friendId : row.friends) {
            if (friendId >= rows.size()) {
                return "user " + std::to_string(row.id) + " lists missing friend " +
                       std::to_string(friendId);
            }
            const std::vector<std::uint64_t>& back = rows[friendId].friends;
            if (std::find(back.begin(), back.end(), row.id) == back.end()) {
                return "friendship " + std::to_string(row.id) + "->" +
                       std::to_string(friendId) + " is one-sided";
            }
        }
    }
    return {};
}

// M-001-S3-dsru
TEST(DurableStoreConcurrency, M_001_S3_dsru_readersSeeConsistentStoreWhileThreeWritersCommit) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    DurableOptions options;
    options.checkpointRecords = 16;

    constexpr std::uint64_t kBaseUsers = 40;
    constexpr std::uint64_t kAddedUsers = 60;
    constexpr std::size_t kPairsPerWriter = 40;
    constexpr int kReaders = 4;
    constexpr int kReaderRounds = 60;

    auto store = mustOpen(path, options);
    ASSERT_NE(store, nullptr);
    for (std::uint64_t id = 0; id < kBaseUsers; ++id) {
        ASSERT_TRUE(store->addUser(member(id)).ok()) << id;
    }

    // Pairs a < b among the first 40 users, split by (a + b) mod 2 so the two
    // friendship writers never touch the same pair.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> pairsOf[2];
    for (std::uint64_t a = 0; a < kBaseUsers; ++a) {
        for (std::uint64_t b = a + 1; b < kBaseUsers; ++b) {
            auto& pairs = pairsOf[(a + b) % 2];
            if (pairs.size() < kPairsPerWriter) {
                pairs.emplace_back(a, b);
            }
        }
    }

    std::vector<std::uint64_t> addedUsersOk;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> addedOk[2];
    std::vector<std::pair<std::uint64_t, std::uint64_t>> removedOk[2];
    std::atomic<int> writerFailures{0};

    std::thread userWriter([&] {
        for (std::uint64_t id = kBaseUsers; id < kBaseUsers + kAddedUsers; ++id) {
            const Status added = store->addUser(member(id));
            if (added.ok()) {
                addedUsersOk.push_back(id);
            } else {
                writerFailures.fetch_add(1);
                ADD_FAILURE() << "addUser " << id << ": " << added.message();
            }
        }
    });
    std::vector<std::thread> friendWriters;
    for (int w = 0; w < 2; ++w) {
        friendWriters.emplace_back([&, w] {
            const auto& pairs = pairsOf[w];
            for (const auto& [a, b] : pairs) {
                const Status added = store->addFriendship(a, b);
                if (added.ok()) {
                    addedOk[w].emplace_back(a, b);
                } else {
                    writerFailures.fetch_add(1);
                    ADD_FAILURE() << "addFriendship " << a << " " << b << ": "
                                  << added.message();
                }
            }
            for (std::size_t i = 0; i < pairs.size(); i += 2) {
                const auto [a, b] = pairs[i];
                const Status removed = store->removeFriendship(a, b);
                if (removed.ok()) {
                    removedOk[w].emplace_back(a, b);
                } else {
                    writerFailures.fetch_add(1);
                    ADD_FAILURE() << "removeFriendship " << a << " " << b << ": "
                                  << removed.message();
                }
            }
        });
    }

    std::atomic<int> readerProblems{0};
    std::mutex firstProblemMutex;
    std::string firstProblem;
    auto report = [&](const std::string& problem) {
        readerProblems.fetch_add(1);
        std::lock_guard<std::mutex> hold(firstProblemMutex);
        if (firstProblem.empty()) {
            firstProblem = problem;
        }
    };
    std::vector<std::thread> readers;
    for (int r = 0; r < kReaders; ++r) {
        readers.emplace_back([&, r] {
            std::mt19937 rng(777u + static_cast<std::uint32_t>(r));
            std::uniform_int_distribution<std::uint64_t> baseId(0, kBaseUsers - 1);
            for (int round = 0; round < kReaderRounds; ++round) {
                const std::uint64_t a = baseId(rng);
                const std::uint64_t b = baseId(rng);
                auto user = store->findUser(a);
                if (!user.ok()) {
                    report("findUser: " + user.status().message());
                } else if (!user.value().has_value() || user.value()->id != a) {
                    report("findUser " + std::to_string(a) + " did not return that user");
                }
                auto friends = store->friendsOf(a);
                if (!friends.ok()) {
                    report("friendsOf: " + friends.status().message());
                }
                auto has = store->isFriend(a, b);
                if (!has.ok()) {
                    report("isFriend: " + has.status().message());
                }
                auto rows = store->readAll();
                if (!rows.ok()) {
                    report("readAll: " + rows.status().message());
                } else {
                    const std::vector<UserRow>& all = rows.value();
                    if (all.size() < kBaseUsers || all.size() > kBaseUsers + kAddedUsers) {
                        report("readAll returned " + std::to_string(all.size()) + " users");
                    }
                    const std::string shape = checkShape(all);
                    if (!shape.empty()) {
                        report("readAll: " + shape);
                    }
                }
                const Status verified = store->verifyIndex();
                if (!verified.ok()) {
                    report("verifyIndex: " + verified.message());
                }
            }
        });
    }

    userWriter.join();
    for (std::thread& t : friendWriters) {
        t.join();
    }
    for (std::thread& t : readers) {
        t.join();
    }

    EXPECT_EQ(writerFailures.load(), 0);
    EXPECT_EQ(readerProblems.load(), 0) << firstProblem;

    Model model;
    for (std::uint64_t id = 0; id < kBaseUsers; ++id) {
        model.addUser(member(id));
    }
    for (std::uint64_t id : addedUsersOk) {
        model.addUser(member(id));
    }
    for (int w = 0; w < 2; ++w) {
        for (const auto& [a, b] : addedOk[w]) {
            model.addFriendship(a, b);
        }
        for (const auto& [a, b] : removedOk[w]) {
            model.removeFriendship(a, b);
        }
    }

    ASSERT_TRUE(store->close().ok());
    store.reset();
    auto reopened = mustOpen(path, options);
    ASSERT_NE(reopened, nullptr);
    const std::vector<UserRow> rows = readNormalized(*reopened);
    EXPECT_EQ(rows.size(), 100u);
    EXPECT_TRUE(rows == model.rows()) << "the reopened store differs from the confirmed calls";
    EXPECT_TRUE(reopened->verifyIndex().ok());
}

// M-001-S8-dsru
TEST(DurableStoreConcurrency, M_001_S8_dsru_readAllDuringReplaceAllSeesOldOrNewRowsOnly) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::vector<UserRow> oldRows = ringRows(50, "old ");
    const std::vector<UserRow> newRows = ringRows(80, "new ");

    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    ASSERT_TRUE(store->replaceAll(oldRows).ok());
    ASSERT_TRUE(readNormalized(*store) == oldRows);

    constexpr int kReaders = 4;
    constexpr int kMaxRounds = 5000;
    constexpr int kRoundsAfterReplace = 20;
    const Clock::time_point deadline = Clock::now() + kDeadline;
    std::atomic<int> readersStarted{0};
    std::atomic<bool> replaced{false};
    std::atomic<int> mixed{0};
    std::atomic<int> failedReads{0};
    std::atomic<int> sawOld{0};
    std::atomic<int> sawNew{0};

    std::vector<std::thread> readers;
    for (int r = 0; r < kReaders; ++r) {
        readers.emplace_back([&] {
            readersStarted.fetch_add(1);
            int afterReplace = 0;
            for (int round = 0; round < kMaxRounds && afterReplace < kRoundsAfterReplace;
                 ++round) {
                if (replaced.load()) {
                    ++afterReplace;
                }
                auto rows = store->readAll();
                if (!rows.ok()) {
                    failedReads.fetch_add(1);
                    continue;
                }
                const std::vector<UserRow> seen = normalized(std::move(rows).value());
                if (seen == oldRows) {
                    sawOld.fetch_add(1);
                } else if (seen == newRows) {
                    sawNew.fetch_add(1);
                } else {
                    mixed.fetch_add(1);
                }
            }
        });
    }
    EXPECT_TRUE(waitUntil(deadline, [&] { return readersStarted.load() == kReaders; }));
    const Status replacedStatus = store->replaceAll(newRows);
    replaced.store(true);
    for (std::thread& t : readers) {
        t.join();
    }

    ASSERT_TRUE(replacedStatus.ok()) << replacedStatus.message();
    EXPECT_EQ(failedReads.load(), 0);
    EXPECT_EQ(mixed.load(), 0) << "a readAll returned neither the 50 old nor the 80 new rows";
    EXPECT_GT(sawNew.load(), 0);
    EXPECT_TRUE(readNormalized(*store) == newRows);
}

// M-001-S9-dsru
TEST(DurableStoreConcurrency, M_001_S9_dsru_readerCallsAfterCloseGetStoreIsClosed) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    for (std::uint64_t id = 0; id < 10; ++id) {
        ASSERT_TRUE(store->addUser(member(id)).ok());
    }
    ASSERT_TRUE(store->addFriendship(0, 1).ok());
    ASSERT_TRUE(store->addFriendship(2, 3).ok());

    constexpr int kReaders = 4;
    constexpr int kCallsAfterClose = 25;
    const Clock::time_point deadline = Clock::now() + kDeadline;
    std::atomic<bool> closeReturned{false};
    std::atomic<int> callsBeforeClose{0};
    std::atomic<int> wrongAfterClose{0};
    std::atomic<int> callsAfterClose{0};
    std::mutex firstWrongMutex;
    std::string firstWrong;
    const std::string closedText = path + ": the store is closed";

    std::vector<std::thread> readers;
    for (int r = 0; r < kReaders; ++r) {
        readers.emplace_back([&, r] {
            int after = 0;
            for (int call = r; after < kCallsAfterClose && Clock::now() < deadline; ++call) {
                const bool started_after_close = closeReturned.load();
                Status status = Status::okStatus();
                const char* name = "";
                switch (call % 5) {
                case 0: {
                    name = "findUser";
                    auto result = store->findUser(1);
                    status = result.ok() ? Status::okStatus() : result.status();
                    break;
                }
                case 1: {
                    name = "friendsOf";
                    auto result = store->friendsOf(0);
                    status = result.ok() ? Status::okStatus() : result.status();
                    break;
                }
                case 2: {
                    name = "isFriend";
                    auto result = store->isFriend(2, 3);
                    status = result.ok() ? Status::okStatus() : result.status();
                    break;
                }
                case 3: {
                    name = "readAll";
                    auto result = store->readAll();
                    status = result.ok() ? Status::okStatus() : result.status();
                    break;
                }
                default:
                    name = "verifyIndex";
                    status = store->verifyIndex();
                    break;
                }
                if (!started_after_close) {
                    callsBeforeClose.fetch_add(1);
                    continue;
                }
                ++after;
                callsAfterClose.fetch_add(1);
                if (status.code() != StatusCode::InvalidArgument ||
                    status.message().find(closedText) == std::string::npos) {
                    wrongAfterClose.fetch_add(1);
                    std::lock_guard<std::mutex> hold(firstWrongMutex);
                    if (firstWrong.empty()) {
                        firstWrong = std::string(name) + ": " + status.message();
                    }
                }
            }
        });
    }

    EXPECT_TRUE(waitUntil(deadline, [&] { return callsBeforeClose.load() >= 4 * kReaders; }));
    const Status closed = store->close();
    closeReturned.store(true);
    for (std::thread& t : readers) {
        t.join();
    }

    EXPECT_TRUE(closed.ok()) << closed.message();
    EXPECT_EQ(callsAfterClose.load(), kReaders * kCallsAfterClose);
    EXPECT_EQ(wrongAfterClose.load(), 0) << firstWrong;
}

// M-001-S12-dsru
TEST(DurableStoreConcurrency, M_001_S12_dsru_poisonedStoreGivesEveryThreadTheSingleThreadError) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    {
        auto store = mustOpen(path);
        ASSERT_NE(store, nullptr);
        ASSERT_TRUE(store->addUser(member(0)).ok());
        ASSERT_TRUE(store->close().ok());
    }
    DurableOptions options;
    options.crashPoint = CrashPoint::OpAfterWalSync;
    auto store = mustOpen(path, options);
    ASSERT_NE(store, nullptr);
    const Status crashed = store->addUser(member(1));
    ASSERT_TRUE(namesCrash(crashed, "OpAfterWalSync")) << crashed.message();

    const Status writeRef = store->addUser(member(1));
    auto findRef = store->findUser(0);
    auto readRef = store->readAll();
    ASSERT_EQ(writeRef.code(), StatusCode::IoError) << writeRef.message();
    ASSERT_FALSE(findRef.ok());
    ASSERT_EQ(findRef.status().code(), StatusCode::IoError) << findRef.status().message();
    ASSERT_FALSE(readRef.ok());
    ASSERT_EQ(readRef.status().code(), StatusCode::IoError) << readRef.status().message();
    const std::string writeText = writeRef.message();
    const std::string findText = findRef.status().message();
    const std::string readText = readRef.status().message();

    constexpr int kThreads = 4;
    constexpr int kRounds = 20;
    std::atomic<int> mismatches{0};
    std::atomic<int> calls{0};
    std::mutex firstMismatchMutex;
    std::string firstMismatch;
    auto check = [&](const char* name, StatusCode code, const std::string& message,
                     const std::string& expected) {
        calls.fetch_add(1);
        if (code != StatusCode::IoError || message != expected) {
            mismatches.fetch_add(1);
            std::lock_guard<std::mutex> hold(firstMismatchMutex);
            if (firstMismatch.empty()) {
                firstMismatch = std::string(name) + ": " + message;
            }
        }
    };
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            for (int round = 0; round < kRounds; ++round) {
                const Status write = store->addUser(member(1));
                check("addUser", write.code(), write.message(), writeText);
                auto found = store->findUser(0);
                if (found.ok()) {
                    check("findUser", StatusCode::Ok, "ok", findText);
                } else {
                    check("findUser", found.status().code(), found.status().message(), findText);
                }
                auto rows = store->readAll();
                if (rows.ok()) {
                    check("readAll", StatusCode::Ok, "ok", readText);
                } else {
                    check("readAll", rows.status().code(), rows.status().message(), readText);
                }
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }

    EXPECT_EQ(calls.load(), 240);
    EXPECT_EQ(mismatches.load(), 0) << firstMismatch;
}

}  // namespace
