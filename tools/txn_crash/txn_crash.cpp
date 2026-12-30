// graphstore_txn_crash: the real program behind the transaction kill -9 loop.
//
//   graphstore_txn_crash run <store> --seed S --txn-users U --txn-friendships F
//   graphstore_txn_crash verify <store> --seed S --txn-users U --txn-friendships F
//                        --acked A
//   graphstore_txn_crash info
//
// run opens an existing store and commits the transactions of txn_model.h
// one after another until it is killed, each with DurableStore::applyBatch.
// It starts at the number after the highest one whose users the store holds,
// so a later run carries on where a killed one stopped. Once the store is
// open it prints and flushes 'start txn=<n>' with that first number, so
// transactions 1..n-1 are durable. After each commit it prints and flushes
// 'committed txn=<n> records=<k>', k being the log records that commit wrote,
// so a printed line means the transaction is durable.
//
// verify checks a store against transactions 1..A, which must all be there in
// full, A + 1, which must be there in full or not at all, and every later one,
// which must be absent, then checks the index with verifyIndex. It prints
// 'verify acked=<A> partial=<p> lost=<l> users=<u>'.
//
// Exit codes: 0 done, 1 a lost or partial transaction or a bad index, 2 usage,
// 4 a store error.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "bench_data.h"
#include "storage/durable_store.h"
#include "storage/status.h"
#include "txn_model.h"

namespace {

using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::txncrash::TxnPlan;

int usage() {
    std::cerr << "usage: graphstore_txn_crash run <store> --seed S --txn-users U"
                 " --txn-friendships F\n"
                 "       graphstore_txn_crash verify <store> --seed S --txn-users U"
                 " --txn-friendships F --acked A\n"
                 "       graphstore_txn_crash info\n";
    return 2;
}

// post: each flag of names given once with a whole value, and no other
//       argument after the store; nothing otherwise
std::optional<std::map<std::string, std::uint64_t>> parseFlags(
    int argc, char** argv, const std::vector<std::string>& names) {
    if (argc != 3 + 2 * static_cast<int>(names.size())) {
        return std::nullopt;
    }
    std::map<std::string, std::uint64_t> values;
    for (int i = 3; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::optional<std::uint64_t> value = graphstore::benchdata::parseWhole(argv[i + 1]);
        bool known = false;
        for (const std::string& name : names) {
            known = known || flag == name;
        }
        if (!known || !value || values.contains(flag)) {
            return std::nullopt;
        }
        values[flag] = *value;
    }
    return values;
}

DurableOptions existing() {
    DurableOptions options;
    options.createIfMissing = false;
    return options;
}

int run(const std::string& path, const TxnPlan& plan) {
    auto opened = DurableStore::openWithRows(path, existing());
    if (!opened.ok()) {
        std::cerr << opened.status().message() << "\n";
        return 4;
    }
    DurableStore& store = *opened.value().store;
    std::uint64_t next = 1;
    for (const graphstore::storage::UserRow& row : opened.value().rows) {
        if (const std::optional<std::uint64_t> n = graphstore::txncrash::transactionOf(row.name)) {
            next = std::max(next, *n + 1);
        }
    }
    std::cout << "start txn=" << next << std::endl;
    // Runs until the kill -9 loop kills it; every pass commits one whole
    // transaction or reports why it could not.
    while (true) {
        const std::optional<std::vector<graphstore::storage::BatchOp>> ops =
            graphstore::txncrash::transactionOps(plan, next, store.userCount());
        if (!ops) {
            std::cerr << path << ": transaction " << next << " has no "
                      << plan.friendships << " distinct friendships to draw\n";
            return 2;
        }
        const graphstore::storage::Status committed = store.applyBatch(*ops);
        if (!committed.ok()) {
            std::cerr << committed.message() << "\n";
            return 4;
        }
        std::cout << "committed txn=" << next << " records=" << store.lastBatch().records
                  << std::endl;
        ++next;
    }
}

int verify(const std::string& path, const TxnPlan& plan, std::uint64_t acked) {
    auto opened = DurableStore::openWithRows(path, existing());
    if (!opened.ok()) {
        std::cerr << opened.status().message() << "\n";
        return 4;
    }
    DurableStore& store = *opened.value().store;
    const graphstore::txncrash::Verdict verdict =
        graphstore::txncrash::verifyTransactions(plan, acked, opened.value().rows);
    const graphstore::storage::Status index = store.verifyIndex();
    const graphstore::storage::Status closed = store.close();
    std::cout << "verify acked=" << acked << " partial=" << verdict.partial
              << " lost=" << verdict.lost << " users=" << verdict.users << "\n";
    if (!verdict.firstProblem.empty()) {
        std::cerr << path << ": " << verdict.firstProblem << "\n";
    }
    if (!index.ok()) {
        std::cerr << index.message() << "\n";
        return 1;
    }
    if (!closed.ok()) {
        std::cerr << closed.message() << "\n";
        return 4;
    }
    return verdict.partial == 0 && verdict.lost == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "info") {
        return graphstore::benchdata::printInfo();
    }
    if (argc < 3) {
        return usage();
    }
    const std::string mode = argv[1];
    const bool verifying = mode == "verify";
    if (mode != "run" && !verifying) {
        return usage();
    }
    std::vector<std::string> names = {"--seed", "--txn-users", "--txn-friendships"};
    if (verifying) {
        names.push_back("--acked");
    }
    const auto flags = parseFlags(argc, argv, names);
    if (!flags || flags->at("--txn-users") == 0) {
        return usage();
    }
    const TxnPlan plan{flags->at("--seed"), flags->at("--txn-users"),
                       flags->at("--txn-friendships")};
    return verifying ? verify(argv[2], plan, flags->at("--acked")) : run(argv[2], plan);
}
