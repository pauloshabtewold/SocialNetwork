#ifndef GRAPHSTORE_TESTS_STORAGE_INDEX_TEST_SUPPORT_H
#define GRAPHSTORE_TESTS_STORAGE_INDEX_TEST_SUPPORT_H

#include <gtest/gtest.h>

#include <algorithm>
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
#include "durable_test_support.h"

// Helpers shared by the milestone-4 durable index tests. Expected answers come
// from the in-memory model or from rows the test wrote, never from the store.
namespace graphstore::test::index {

using storage::DurableStore;
using storage::LookupPath;
using storage::Status;
using storage::StatusCode;
using storage::UserRow;
using test::durable::Model;

inline std::string idxPathOf(const std::string& storePath) {
    return storePath + ".idx";
}

inline const char* pathName(LookupPath path) {
    return path == LookupPath::Index ? "Index" : "Scan";
}

enum class OpKind { AddUser, AddFriendship, RemoveFriendship, ReplaceAll, Checkpoint };

struct Op {
    OpKind kind;
    UserRow row;
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    std::vector<UserRow> rows;
};

inline std::vector<UserRow> randomRows(std::mt19937& rng) {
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

// A valid next operation for the model: every op it returns must succeed on a
// healthy store.
inline Op nextOp(std::mt19937& rng, const Model& model) {
    const std::uint64_t users = model.userCount();
    const unsigned roll = rng() % 100;
    if (roll < 5) {
        return {OpKind::ReplaceAll, {}, 0, 0, randomRows(rng)};
    }
    if (roll < 12) {
        return {OpKind::Checkpoint, {}, 0, 0, {}};
    }
    if (roll < 32 && !model.friendships().empty()) {
        const auto pairs = model.friendships();
        const auto [a, b] = pairs[rng() % pairs.size()];
        return {OpKind::RemoveFriendship, {}, a, b, {}};
    }
    if (roll < 72 && users >= 2) {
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

inline Status applyToStore(DurableStore& store, const Op& op) {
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

inline void applyToModel(Model& model, const Op& op) {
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

// post: the row as findUser returns it: the user fields with no friends
inline UserRow withoutFriends(const UserRow& row) {
    return {row.id, row.name, row.birthYear, row.zip, {}};
}

// Checks findUser, friendsOf and isFriend on path against rows (friend lists
// sorted). Every id and the unknown ids n and n + 1000000 are looked up;
// isFriend is asked for every friend and, with allPairs, for every other id
// too, else for three ids derived from the asked one.
inline ::testing::AssertionResult lookupsMatch(DurableStore& store,
                                               const std::vector<UserRow>& rows,
                                               LookupPath path, bool allPairs) {
    const std::uint64_t n = rows.size();
    auto fail = [&](const std::string& what) {
        return ::testing::AssertionFailure() << pathName(path) << " lookup: " << what;
    };
    auto isFriendIs = [&](std::uint64_t a, std::uint64_t b,
                          bool expected) -> std::optional<::testing::AssertionResult> {
        auto got = store.isFriend(a, b, path);
        if (!got.ok()) {
            return fail("isFriend(" + std::to_string(a) + ", " + std::to_string(b) +
                        "): " + got.status().message());
        }
        if (got.value() != expected) {
            return fail("isFriend(" + std::to_string(a) + ", " + std::to_string(b) +
                        ") is " + (got.value() ? "true" : "false"));
        }
        return std::nullopt;
    };

    for (std::uint64_t id = 0; id < n; ++id) {
        auto user = store.findUser(id, path);
        if (!user.ok()) {
            return fail("findUser(" + std::to_string(id) + "): " + user.status().message());
        }
        if (!user.value().has_value() || *user.value() != withoutFriends(rows[id])) {
            return fail("findUser(" + std::to_string(id) + ") differs from the model");
        }
        auto friends = store.friendsOf(id, path);
        if (!friends.ok()) {
            return fail("friendsOf(" + std::to_string(id) + "): " + friends.status().message());
        }
        if (friends.value() != rows[id].friends) {
            return fail("friendsOf(" + std::to_string(id) + ") differs from the model");
        }
        for (std::uint64_t friendId : rows[id].friends) {
            if (auto failed = isFriendIs(id, friendId, true)) {
                return *failed;
            }
        }
        std::vector<std::uint64_t> others;
        if (allPairs) {
            for (std::uint64_t other = 0; other <= n; ++other) {
                others.push_back(other);
            }
        } else {
            others = {(id + 1) % n, (id * 7 + 3) % n, n};
        }
        for (std::uint64_t other : others) {
            const bool expected =
                std::binary_search(rows[id].friends.begin(), rows[id].friends.end(), other);
            if (auto failed = isFriendIs(id, other, expected)) {
                return *failed;
            }
        }
    }

    for (std::uint64_t unknown : {n, n + 1000000}) {
        auto user = store.findUser(unknown, path);
        if (!user.ok()) {
            return fail("findUser(" + std::to_string(unknown) + "): " + user.status().message());
        }
        if (user.value().has_value()) {
            return fail("findUser(" + std::to_string(unknown) + ") found a user");
        }
        auto friends = store.friendsOf(unknown, path);
        if (!friends.ok()) {
            return fail("friendsOf(" + std::to_string(unknown) + "): " +
                        friends.status().message());
        }
        if (!friends.value().empty()) {
            return fail("friendsOf(" + std::to_string(unknown) + ") is not empty");
        }
        if (auto failed = isFriendIs(unknown, 0, false)) {
            return *failed;
        }
        if (n > 0) {
            if (auto failed = isFriendIs(0, unknown, false)) {
                return *failed;
            }
        }
    }
    return ::testing::AssertionSuccess();
}

inline ::testing::AssertionResult verifyOk(DurableStore& store) {
    const Status verified = store.verifyIndex();
    if (!verified.ok()) {
        return ::testing::AssertionFailure() << "verifyIndex: " << verified.message();
    }
    return ::testing::AssertionSuccess();
}

}  // namespace graphstore::test::index

#endif
