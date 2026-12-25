#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"
#include "index_test_support.h"

namespace {

using graphstore::storage::CrashPoint;
using graphstore::storage::crashPointName;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::kPageSize;
using graphstore::storage::LookupPath;
using graphstore::storage::Status;
using graphstore::storage::UserRow;
using graphstore::test::TempDir;
using graphstore::test::durable::Model;
using graphstore::test::durable::NamedCrashPoint;
using graphstore::test::durable::namesCrash;
using graphstore::test::durable::readNormalized;
using graphstore::test::index::applyToModel;
using graphstore::test::index::applyToStore;
using graphstore::test::index::lookupsMatch;
using graphstore::test::index::nextOp;
using graphstore::test::index::Op;
using graphstore::test::index::verifyOk;

// All 14 crash points with the names crashPointName must give them.
constexpr std::array<NamedCrashPoint, 14> kAllCrashPoints{{
    {CrashPoint::OpAfterWalWrite, "OpAfterWalWrite"},
    {CrashPoint::OpAfterWalSync, "OpAfterWalSync"},
    {CrashPoint::CheckpointAfterFlush, "CheckpointAfterFlush"},
    {CrashPoint::CheckpointAfterDataSync, "CheckpointAfterDataSync"},
    {CrashPoint::CheckpointAfterWalTempSync, "CheckpointAfterWalTempSync"},
    {CrashPoint::CheckpointAfterWalRename, "CheckpointAfterWalRename"},
    {CrashPoint::ReplaceAfterCheckpoint, "ReplaceAfterCheckpoint"},
    {CrashPoint::ReplaceAfterSnapshotTempSync, "ReplaceAfterSnapshotTempSync"},
    {CrashPoint::ReplaceAfterSnapshotRename, "ReplaceAfterSnapshotRename"},
    {CrashPoint::RecoveryAfterReplay, "RecoveryAfterReplay"},
    {CrashPoint::RecoveryAfterDataSync, "RecoveryAfterDataSync"},
    {CrashPoint::ReplaceAfterIndexRemove, "ReplaceAfterIndexRemove"},
    {CrashPoint::IndexBuildAfterTempSync, "IndexBuildAfterTempSync"},
    {CrashPoint::IndexBuildAfterRename, "IndexBuildAfterRename"},
}};

// M-002-S3-jjoa
TEST(IndexCrash, M_002_S3_jjoa_bplx_reopenAfterEveryCrashPointMatchesModelAndVerifiesIndex) {
    DurableOptions healthy;
    healthy.cacheBytes = 8 * kPageSize;
    healthy.checkpointRecords = 8;

    std::array<int, kAllCrashPoints.size()> fired{};
    for (std::uint32_t seed = 0; seed < 200; ++seed) {
        std::mt19937 rng(seed);
        // 10 to 30 ops per seed, shorter than durable_property_test's 30 to
        // 120, so 200 seeds of synced writes stay within the suite time budget.
        const std::size_t opCount = 10 + rng() % 21;
        const std::size_t crashingFrom = rng() % opCount;
        // Each point gets every 14th seed, so all 14 are run.
        const std::size_t pointIndex = seed % kAllCrashPoints.size();
        const NamedCrashPoint named = kAllCrashPoints[pointIndex];
        ASSERT_EQ(crashPointName(named.point), named.name);
        DurableOptions crashing = healthy;
        crashing.crashPoint = named.point;

        TempDir dir;
        const std::string path = (dir.path() / "store.db").string();
        Model confirmed;
        std::optional<Op> inFlight;

        // Ops before crashingFrom run on a handle without a crash point, which
        // is then dropped with its log records left for recovery.
        {
            auto opened = DurableStore::open(path, healthy);
            ASSERT_TRUE(opened.ok()) << "seed " << seed << ": " << opened.status().message();
            DurableStore& store = *opened.value();
            for (std::size_t i = 0; i < crashingFrom; ++i) {
                const Op op = nextOp(rng, confirmed);
                const Status status = applyToStore(store, op);
                ASSERT_TRUE(status.ok()) << "seed " << seed << " op " << i << ": "
                                         << status.message();
                applyToModel(confirmed, op);
            }
        }

        {
            auto opened = DurableStore::open(path, crashing);
            if (!opened.ok()) {
                // A recovery or index build crash point stops the open itself.
                ASSERT_TRUE(namesCrash(opened.status(), named.name))
                    << "seed " << seed << " point " << named.name << ": "
                    << opened.status().message();
                ++fired[pointIndex];
            } else {
                DurableStore& store = *opened.value();
                for (std::size_t i = crashingFrom; i < opCount; ++i) {
                    const Op op = nextOp(rng, confirmed);
                    const Status status = applyToStore(store, op);
                    if (!status.ok()) {
                        ASSERT_TRUE(namesCrash(status, named.name))
                            << "seed " << seed << " op " << i << " point " << named.name << ": "
                            << status.message();
                        ++fired[pointIndex];
                        inFlight = op;
                        break;
                    }
                    applyToModel(confirmed, op);
                }
            }
        }

        auto reopened = DurableStore::open(path, healthy);
        ASSERT_TRUE(reopened.ok()) << "seed " << seed << " point " << named.name << ": "
                                   << reopened.status().message();
        DurableStore& store = *reopened.value();
        ASSERT_TRUE(verifyOk(store)) << "seed " << seed << " point " << named.name;
        const std::vector<UserRow> rows = readNormalized(store);
        std::vector<UserRow> expected = confirmed.rows();
        if (rows != expected) {
            ASSERT_TRUE(inFlight.has_value())
                << "seed " << seed << " point " << named.name
                << ": reopened rows differ from the confirmed ops and no op was in flight";
            Model withInFlight = confirmed;
            applyToModel(withInFlight, *inFlight);
            expected = withInFlight.rows();
            ASSERT_TRUE(rows == expected)
                << "seed " << seed << " point " << named.name
                << ": reopened rows match neither the confirmed ops nor the confirmed ops "
                   "plus the in-flight op";
        }
        ASSERT_TRUE(lookupsMatch(store, expected, LookupPath::Index, false))
            << "seed " << seed << " point " << named.name;
    }

    for (std::size_t i = 0; i < kAllCrashPoints.size(); ++i) {
        EXPECT_GT(fired[i], 0) << kAllCrashPoints[i].name << " never fired in 200 seeds";
    }
}

}  // namespace
