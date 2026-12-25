#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "storage/durable_store.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"

namespace {

using graphstore::storage::CrashPoint;
using graphstore::storage::crashPointName;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::test::TempDir;
using graphstore::test::durable::Bytes;
using graphstore::test::durable::copyFile;
using graphstore::test::durable::kCrashPoints;
using graphstore::test::durable::Model;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::NamedCrashPoint;
using graphstore::test::durable::namesCrash;
using graphstore::test::durable::readBytes;
using graphstore::test::durable::readNormalized;

DurableOptions withCrashPoint(CrashPoint point) {
    DurableOptions options;
    options.crashPoint = point;
    return options;
}

UserRow member(std::uint64_t id) {
    return {id, "member " + std::to_string(id), 1970 + id, 70000 + id, {}};
}

// Users 0..5 and the friendships 0-1, 1-2 and 2-3, every call confirmed.
// The store is closed when close is true and dropped with log records left
// otherwise.
void writeConfirmedBase(const std::string& path, Model* model, bool close) {
    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    for (std::uint64_t id = 0; id < 6; ++id) {
        ASSERT_TRUE(store->addUser(member(id)).ok());
        model->addUser(member(id));
    }
    for (std::uint64_t a = 0; a < 3; ++a) {
        ASSERT_TRUE(store->addFriendship(a, a + 1).ok());
        model->addFriendship(a, a + 1);
    }
    if (close) {
        const Status closed = store->close();
        ASSERT_TRUE(closed.ok()) << closed.message();
    }
}

std::vector<UserRow> replacementRows() {
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < 4; ++id) {
        rows.push_back({id, "replacement " + std::to_string(id), 2001, 80000 + id, {}});
    }
    rows[0].friends = {3};
    rows[3].friends = {0};
    return rows;
}

bool isRecoveryPoint(CrashPoint point) {
    return point == CrashPoint::RecoveryAfterReplay || point == CrashPoint::RecoveryAfterDataSync;
}

bool isCheckpointPoint(CrashPoint point) {
    return point == CrashPoint::CheckpointAfterFlush ||
           point == CrashPoint::CheckpointAfterDataSync ||
           point == CrashPoint::CheckpointAfterWalTempSync ||
           point == CrashPoint::CheckpointAfterWalRename;
}

bool isReplacePoint(CrashPoint point) {
    return point == CrashPoint::ReplaceAfterCheckpoint ||
           point == CrashPoint::ReplaceAfterSnapshotTempSync ||
           point == CrashPoint::ReplaceAfterSnapshotRename;
}

class DurableCrash : public ::testing::TestWithParam<NamedCrashPoint> {};

// M-002-S15-rzxd
TEST_P(DurableCrash, M_002_S15_rzxd_crashKeepsConfirmedAndAtomicInFlight) {
    const NamedCrashPoint named = GetParam();
    EXPECT_EQ(crashPointName(named.point), named.name);
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    Model before;

    if (isRecoveryPoint(named.point)) {
        writeConfirmedBase(path, &before, false);
        ASSERT_FALSE(HasFatalFailure());
        auto opened = DurableStore::open(path, withCrashPoint(named.point));
        ASSERT_FALSE(opened.ok());
        EXPECT_TRUE(namesCrash(opened.status(), named.name)) << opened.status().message();
        EXPECT_NE(opened.status().message().find(path), std::string::npos)
            << opened.status().message();
        auto reopened = mustOpen(path);
        ASSERT_NE(reopened, nullptr);
        EXPECT_EQ(readNormalized(*reopened), before.rows());
        return;
    }

    writeConfirmedBase(path, &before, true);
    ASSERT_FALSE(HasFatalFailure());
    Model after;
    Status inFlight = Status::okStatus();
    {
        auto store = mustOpen(path, withCrashPoint(named.point));
        ASSERT_NE(store, nullptr);
        if (named.point == CrashPoint::OpAfterWalWrite || named.point == CrashPoint::OpAfterWalSync) {
            after = before;
            after.addFriendship(4, 5);
            inFlight = store->addFriendship(4, 5);
        } else {
            // Confirmed changes made on the crashing handle before the crash.
            ASSERT_TRUE(store->addUser(member(6)).ok());
            before.addUser(member(6));
            ASSERT_TRUE(store->addFriendship(3, 6).ok());
            before.addFriendship(3, 6);
            after = before;
            if (isCheckpointPoint(named.point)) {
                inFlight = store->checkpoint();
            } else {
                ASSERT_TRUE(isReplacePoint(named.point));
                after.replaceAll(replacementRows());
                inFlight = store->replaceAll(replacementRows());
            }
        }
    }
    EXPECT_TRUE(namesCrash(inFlight, named.name)) << inFlight.message();
    EXPECT_NE(inFlight.message().find(path), std::string::npos) << inFlight.message();

    auto reopened = mustOpen(path);
    ASSERT_NE(reopened, nullptr);
    const std::vector<UserRow> rows = readNormalized(*reopened);
    EXPECT_TRUE(rows == before.rows() || rows == after.rows())
        << "rows after the crash at " << named.name
        << " match neither the confirmed state nor the confirmed state plus the in-flight change";
}

INSTANTIATE_TEST_SUITE_P(EveryPoint, DurableCrash, ::testing::ValuesIn(kCrashPoints),
                         [](const ::testing::TestParamInfo<NamedCrashPoint>& info) {
                             return std::string(info.param.name);
                         });

// M-002-S16-rzxd
TEST(DurableCrash, M_002_S16_rzxd_interruptedRecoveryMatchesUninterrupted) {
    for (const CrashPoint point : {CrashPoint::RecoveryAfterReplay, CrashPoint::RecoveryAfterDataSync}) {
        const char* name = point == CrashPoint::RecoveryAfterReplay ? "RecoveryAfterReplay"
                                                                    : "RecoveryAfterDataSync";
        TempDir dir;
        const std::string path = (dir.path() / "store.db").string();
        std::filesystem::create_directory(dir.path() / "copy");
        const std::string copyPath = (dir.path() / "copy" / "store.db").string();
        Model model;
        writeConfirmedBase(path, &model, false);
        ASSERT_FALSE(HasFatalFailure());
        copyFile(path, copyPath);
        copyFile(walPathFor(path), walPathFor(copyPath));

        {
            auto interrupted = DurableStore::open(path, withCrashPoint(point));
            ASSERT_FALSE(interrupted.ok()) << name;
            EXPECT_TRUE(namesCrash(interrupted.status(), name)) << interrupted.status().message();
        }
        auto resumed = mustOpen(path);
        ASSERT_NE(resumed, nullptr) << name;
        auto uninterrupted = mustOpen(copyPath);
        ASSERT_NE(uninterrupted, nullptr) << name;

        const std::vector<UserRow> resumedRows = readNormalized(*resumed);
        EXPECT_EQ(resumedRows, readNormalized(*uninterrupted)) << name;
        EXPECT_EQ(resumedRows, model.rows()) << name;
    }
}

// M-002-S17-rzxd
TEST(DurableCrash, M_002_S17_rzxd_poisonedStoreRefusesWritesAndKeepsBytes) {
    for (const CrashPoint point : {CrashPoint::OpAfterWalWrite, CrashPoint::CheckpointAfterFlush}) {
        const char* name =
            point == CrashPoint::OpAfterWalWrite ? "OpAfterWalWrite" : "CheckpointAfterFlush";
        TempDir dir;
        const std::string path = (dir.path() / "store.db").string();
        Model model;
        writeConfirmedBase(path, &model, true);
        ASSERT_FALSE(HasFatalFailure());

        auto store = mustOpen(path, withCrashPoint(point));
        ASSERT_NE(store, nullptr) << name;
        const Status crashed = point == CrashPoint::OpAfterWalWrite ? store->addFriendship(4, 5)
                                                                    : store->checkpoint();
        ASSERT_TRUE(namesCrash(crashed, name)) << crashed.message();

        const Bytes dataBefore = readBytes(path);
        const Bytes walBefore = readBytes(walPathFor(path));
        auto expectRefused = [&](const Status& status, const char* call) {
            EXPECT_EQ(status.code(), StatusCode::IoError) << name << " " << call << ": "
                                                          << status.message();
            EXPECT_NE(status.message().find(path), std::string::npos)
                << name << " " << call << ": " << status.message();
            EXPECT_NE(status.message().find(name), std::string::npos)
                << name << " " << call << ": " << status.message();
        };
        expectRefused(store->addUser(member(6)), "addUser");
        expectRefused(store->addFriendship(3, 5), "addFriendship");
        expectRefused(store->removeFriendship(0, 1), "removeFriendship");
        expectRefused(store->replaceAll(replacementRows()), "replaceAll");
        expectRefused(store->checkpoint(), "checkpoint");
        EXPECT_TRUE(readBytes(path) == dataBefore) << name;
        EXPECT_TRUE(readBytes(walPathFor(path)) == walBefore) << name;
    }
}

}  // namespace
