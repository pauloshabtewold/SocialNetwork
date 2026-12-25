#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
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

namespace {

using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::kPageSize;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::test::TempDir;
using graphstore::test::durable::kCrashPoints;
using graphstore::test::durable::Model;
using graphstore::test::durable::NamedCrashPoint;
using graphstore::test::durable::namesCrash;
using graphstore::test::durable::readNormalized;

enum class OpKind { AddUser, AddFriendship, RemoveFriendship, ReplaceAll, Checkpoint };

struct Op {
    OpKind kind;
    UserRow row;
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    std::vector<UserRow> rows;
};

std::vector<UserRow> randomRows(std::mt19937& rng) {
    const std::uint64_t count = rng() % 16;
    std::vector<UserRow> rows;
    for (std::uint64_t id = 0; id < count; ++id) {
        rows.push_back({id, "r" + std::to_string(rng() % 1000), 1950 + rng() % 60,
                        10000 + rng() % 9000, {}});
    }
    for (std::uint64_t a = 0; a < count; ++a) {
        for (std::uint64_t b = a + 1; b < count; ++b) {
            if (rng() % 4 == 0) {
                rows[a].friends.push_back(b);
                rows[b].friends.push_back(a);
            }
        }
    }
    return rows;
}

// A valid next operation for the model: every op the generator returns must
// succeed on a healthy store.
Op nextOp(std::mt19937& rng, const Model& model) {
    const std::uint64_t users = model.userCount();
    const unsigned roll = rng() % 100;
    if (roll < 3) {
        return {OpKind::ReplaceAll, {}, 0, 0, randomRows(rng)};
    }
    if (roll < 10) {
        return {OpKind::Checkpoint, {}, 0, 0, {}};
    }
    if (roll < 30 && !model.friendships().empty()) {
        const auto pairs = model.friendships();
        const auto [a, b] = pairs[rng() % pairs.size()];
        return {OpKind::RemoveFriendship, {}, a, b, {}};
    }
    if (roll < 70 && users >= 2) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            const std::uint64_t a = rng() % users;
            const std::uint64_t b = rng() % users;
            if (a != b && !model.hasFriendship(a, b)) {
                return {OpKind::AddFriendship, {}, a, b, {}};
            }
        }
    }
    const UserRow row{users, "p" + std::to_string(users) + std::string(rng() % 200, 'q'),
                      1900 + rng() % 120, rng() % 100000, {}};
    return {OpKind::AddUser, row, 0, 0, {}};
}

Status applyToStore(DurableStore& store, const Op& op) {
    switch (op.kind) {
        case OpKind::AddUser:
            return store.addUser(op.row);
        case OpKind::AddFriendship:
            return store.addFriendship(op.a, op.b);
        case OpKind::RemoveFriendship:
            return store.removeFriendship(op.a, op.b);
        case OpKind::ReplaceAll:
            return store.replaceAll(op.rows);
        case OpKind::Checkpoint:
            return store.checkpoint();
    }
    return Status(StatusCode::InvalidArgument, "unknown op");
}

void applyToModel(Model& model, const Op& op) {
    switch (op.kind) {
        case OpKind::AddUser:
            model.addUser(op.row);
            break;
        case OpKind::AddFriendship:
            model.addFriendship(op.a, op.b);
            break;
        case OpKind::RemoveFriendship:
            model.removeFriendship(op.a, op.b);
            break;
        case OpKind::ReplaceAll:
            model.replaceAll(op.rows);
            break;
        case OpKind::Checkpoint:
            break;
    }
}

// M-002-S18-rzxd
TEST(DurableProperty, M_002_S18_rzxd_reopenAfterRandomCrashMatchesModel) {
    DurableOptions healthy;
    healthy.cacheBytes = 8 * kPageSize;
    healthy.checkpointRecords = 8;

    for (std::uint32_t seed = 0; seed < 200; ++seed) {
        std::mt19937 rng(seed);
        const std::size_t opCount = 30 + rng() % 91;
        const std::size_t crashingFrom = rng() % opCount;
        const NamedCrashPoint named = kCrashPoints[rng() % kCrashPoints.size()];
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
                // A recovery crash point stops the open itself.
                ASSERT_TRUE(namesCrash(opened.status(), named.name))
                    << "seed " << seed << " point " << named.name << ": "
                    << opened.status().message();
            } else {
                DurableStore& store = *opened.value();
                for (std::size_t i = crashingFrom; i < opCount; ++i) {
                    const Op op = nextOp(rng, confirmed);
                    const Status status = applyToStore(store, op);
                    if (!status.ok()) {
                        ASSERT_TRUE(namesCrash(status, named.name))
                            << "seed " << seed << " op " << i << " point " << named.name << ": "
                            << status.message();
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
        const std::vector<UserRow> rows = readNormalized(*reopened.value());
        if (rows == confirmed.rows()) {
            continue;
        }
        ASSERT_TRUE(inFlight.has_value())
            << "seed " << seed << " point " << named.name
            << ": reopened rows differ from the confirmed ops and no op was in flight";
        Model withInFlight = confirmed;
        applyToModel(withInFlight, *inFlight);
        ASSERT_TRUE(rows == withInFlight.rows())
            << "seed " << seed << " point " << named.name
            << ": reopened rows match neither the confirmed ops nor the confirmed ops plus the "
               "in-flight op";
    }
}

}  // namespace
