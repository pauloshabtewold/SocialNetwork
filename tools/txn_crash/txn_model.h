#ifndef GRAPHSTORE_TOOLS_TXN_CRASH_TXN_MODEL_H
#define GRAPHSTORE_TOOLS_TXN_CRASH_TXN_MODEL_H

// The transactions graphstore_txn_crash commits and the check of a store
// against them after a kill -9. Every transaction is derived from the seed,
// its number and the id its first new user gets, so the verifier rebuilds
// each one from the store's own rows without a log of its own.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "storage/durable_store.h"
#include "storage/user_store.h"

namespace graphstore::txncrash {

// --seed, --txn-users and --txn-friendships.
struct TxnPlan {
    std::uint64_t seed = 0;
    std::uint64_t users = 0;
    std::uint64_t friendships = 0;
};

// post: the name of new user i of transaction n: 't<n>-<i>'
std::string userName(std::uint64_t n, std::uint64_t i);

// post: n for a name 't<n>-<i>', nothing for any other name
std::optional<std::uint64_t> transactionOf(const std::string& name);

// pre: plan.users >= 1
// post: transaction n when its first new user gets id base: plan.users
//       add-user ops named by userName, then plan.friendships add-friend ops,
//       each between one of those new users and a distinct other user with an
//       id below base + plan.users, no pair twice; nothing when the seeded
//       draw cannot find that many distinct pairs within its bounded tries
std::optional<std::vector<storage::BatchOp>> transactionOps(const TxnPlan& plan, std::uint64_t n,
                                                            std::uint64_t base);

struct Verdict {
    // Transactions 1..acked not wholly in the store.
    std::uint64_t lost = 0;
    // Later transactions partly in the store: acked + 1 counts when it is
    // neither whole nor absent, any later one when any part of it is there.
    std::uint64_t partial = 0;
    std::uint64_t users = 0;
    // The first problem found, for the error line; empty when none.
    std::string firstProblem;
};

// post: rows checked against transactions 1..acked (each wholly present),
//       acked + 1 (wholly present or wholly absent) and every later one
//       (absent)
Verdict verifyTransactions(const TxnPlan& plan, std::uint64_t acked,
                           const std::vector<storage::UserRow>& rows);

}  // namespace graphstore::txncrash

#endif
