// The deterministic transaction plan of txn_model.h: the writer and the
// verifier each derive transaction n from the same plan, so a killed run is
// checked without the writer recording what it wrote.

#include "txn_model.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <random>
#include <set>
#include <utility>

namespace graphstore::txncrash {

namespace {

// Tries per friendship before the draw gives up, so a plan asking for more
// distinct pairs than exist ends instead of looping.
constexpr std::uint64_t kTriesPerFriendship = 1000;

std::pair<std::uint64_t, std::uint64_t> ordered(std::uint64_t a, std::uint64_t b) {
    return a < b ? std::pair{a, b} : std::pair{b, a};
}

}  // namespace

std::string userName(std::uint64_t n, std::uint64_t i) {
    return "t" + std::to_string(n) + "-" + std::to_string(i);
}

std::optional<std::uint64_t> transactionOf(const std::string& name) {
    if (name.size() < 4 || name[0] != 't') {
        return std::nullopt;
    }
    const std::size_t dash = name.find('-');
    if (dash == std::string::npos || dash == 1 || dash + 1 == name.size()) {
        return std::nullopt;
    }
    const auto digits = [](const std::string& text) {
        return !text.empty() && std::all_of(text.begin(), text.end(),
                                            [](char c) { return c >= '0' && c <= '9'; });
    };
    const std::string n = name.substr(1, dash - 1);
    if (!digits(n) || !digits(name.substr(dash + 1)) || n.size() > 18) {
        return std::nullopt;
    }
    return std::stoull(n);
}

std::optional<std::vector<storage::BatchOp>> transactionOps(const TxnPlan& plan, std::uint64_t n,
                                                            std::uint64_t base) {
    std::vector<storage::BatchOp> ops;
    for (std::uint64_t i = 0; i < plan.users; ++i) {
        storage::BatchOp op;
        op.kind = storage::BatchOp::Kind::AddUser;
        op.row = {base + i, userName(n, i), 1950 + (n + i) % 60, 10000 + (n * 7 + i) % 90000, {}};
        ops.push_back(std::move(op));
    }
    // One stream per transaction, so transaction n is the same whichever
    // round or process commits it.
    std::mt19937_64 rng(plan.seed ^ (n * 0x9E3779B97F4A7C15ull));
    const std::uint64_t all = base + plan.users;
    std::set<std::pair<std::uint64_t, std::uint64_t>> pairs;
    std::uint64_t tries = 0;
    while (pairs.size() < plan.friendships) {
        if (++tries > kTriesPerFriendship * plan.friendships) {
            return std::nullopt;
        }
        const std::uint64_t a = base + rng() % plan.users;
        const std::uint64_t b = rng() % all;
        // a is new in this transaction, so no pair with it is stored yet.
        if (a == b || !pairs.insert(ordered(a, b)).second) {
            continue;
        }
        ops.push_back({storage::BatchOp::Kind::AddFriendship, {}, a, b});
    }
    return ops;
}

namespace {

// Transaction number -> the ids of its users by user index.
using FoundUsers = std::map<std::uint64_t, std::map<std::uint64_t, std::uint64_t>>;

FoundUsers usersByTransaction(const std::vector<storage::UserRow>& rows) {
    FoundUsers found;
    for (const storage::UserRow& row : rows) {
        if (const std::optional<std::uint64_t> n = transactionOf(row.name)) {
            const std::string index = row.name.substr(row.name.find('-') + 1);
            found[*n][std::stoull(index)] = row.id;
        }
    }
    return found;
}

// post: whether every friendship ops adds is stored in rows
bool friendshipsStored(const std::vector<storage::BatchOp>& ops,
                       const std::vector<storage::UserRow>& rows) {
    for (const storage::BatchOp& op : ops) {
        if (op.kind != storage::BatchOp::Kind::AddFriendship) {
            continue;
        }
        if (op.a >= rows.size() || op.b >= rows.size()) {
            return false;
        }
        const std::vector<std::uint64_t>& friends = rows[op.a].friends;
        if (std::find(friends.begin(), friends.end(), op.b) == friends.end()) {
            return false;
        }
    }
    return true;
}

// post: whether transaction n is wholly in rows
bool transactionWhole(const TxnPlan& plan, std::uint64_t n, const FoundUsers& found,
                      const std::vector<storage::UserRow>& rows) {
    const auto it = found.find(n);
    if (it == found.end() || it->second.size() != plan.users) {
        return false;
    }
    const std::uint64_t base = it->second.begin()->second;
    for (std::uint64_t i = 0; i < plan.users; ++i) {
        const auto user = it->second.find(i);
        if (user == it->second.end() || user->second != base + i) {
            return false;
        }
    }
    const std::optional<std::vector<storage::BatchOp>> ops = transactionOps(plan, n, base);
    return ops && friendshipsStored(*ops, rows);
}

}  // namespace

Verdict verifyTransactions(const TxnPlan& plan, std::uint64_t acked,
                           const std::vector<storage::UserRow>& rows) {
    Verdict verdict;
    verdict.users = rows.size();
    const FoundUsers found = usersByTransaction(rows);
    const auto problem = [&](const std::string& text) {
        if (verdict.firstProblem.empty()) {
            verdict.firstProblem = text;
        }
    };
    for (std::uint64_t n = 1; n <= acked; ++n) {
        if (!transactionWhole(plan, n, found, rows)) {
            ++verdict.lost;
            problem("acknowledged transaction " + std::to_string(n) + " is not wholly present");
        }
    }
    for (const auto& [n, users] : found) {
        if (n <= acked || (n == acked + 1 && transactionWhole(plan, n, found, rows))) {
            continue;
        }
        ++verdict.partial;
        problem(n == acked + 1 ? "transaction " + std::to_string(n) + " is partly present: " +
                                     std::to_string(users.size()) + " of its users"
                               : "transaction " + std::to_string(n) +
                                     " is present after the last acknowledged one");
    }
    return verdict;
}

}  // namespace graphstore::txncrash
