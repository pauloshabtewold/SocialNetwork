# GraphStore study guide, part 8: transactions

This guide covers milestone 10: several changes that commit together or not at all, in the
write-ahead log (`src/storage/wal.h`), the durable store (`DurableStore::applyBatch`), the
`Transaction` class in `src/db` and the `begin`, `commit` and `rollback` lines of `graphstore shell`
and `graphstore_server`. Each part says how the code works, why it was built that way, what else
was considered, likely interview questions with answers, and exercises to code yourself. Read
[part 3](03-wal-recovery.md) first, and run the quickstart in the README so a configured `build`
directory exists. Tests you write go in files of your own under `tests/m10_txn`, added to
`m10_txn_tests` in `tests/m10_txn/CMakeLists.txt`; keep the `M10_` prefix the file gives every
test, because other ctests count tests by name patterns. Measured results are in
[docs/measurements-m9-m12.md](../measurements-m9-m12.md).

## Part 1: Log groups and crash atomicity

### How it works here

A single change is one log record, and one CRC32 makes it all-or-nothing. A transaction can touch
more pages than one record holds (`kWalMaxImages`), so log format version 2 gives every record a
flags field. Bit 0, `kWalRecordMore`, says that more records of the same group follow. A group is
the records up to and including the first one without the bit, so a single change is a group of
one record and nothing about it changed.

`DurableStore::applyBatch` builds every change of a transaction into one `PendingOp`, sorts the
pages by id and cuts them into records of at most `kWalMaxImages` images. Record i gets LSN
base + i. Each record is appended and synced before the next one is written, and the buffer pool
frames take the images only after the closing record is synced.

`WriteAheadLog::open` scans the records as before, applies the torn-tail rule as before, and then
cuts every record after the last closing record. Those records belong to a group a crash left
open. It truncates the file there, syncs it and counts them in `groupRecordsCut`, so replay,
`recordCount` and `nextLsn` see closed groups only and the next record reuses the cut LSNs.

A version 1 log has no flags; its reserved bytes are read as zero, so every version 1 record is a
group of one. A store opened on a version 1 log gets a fresh version 2 log before its first write.

### Why this way

Syncing each record before the next keeps at most one record unsynced at any time, which is
exactly what the torn-tail rule of part 3 assumes, so that rule and its tests did not change.
Installing the images only after the closing record is synced keeps the no-steal property of a
single change: the data file never holds a page of a group that is not closed, so no undo is ever
needed. Cutting the open group at open, rather than teaching recovery about groups, keeps
`recoverStore` unchanged.

The version bump matters because a version 1 binary never read the reserved bytes: it would
replay the first records of a group as if they were complete. With version 2 in the header it
refuses the log instead.

### Alternatives considered

- One record per transaction with a larger `kWalMaxImages`. Rejected: the torn-tail bound is one
  record of `kWalMaxImages` images, and raising it changes when damage is cut and when it is
  refused.
- A separate commit record after the data records. Rejected: one more record type and more states
  to recover, where a flag on the records already in the group says the same thing.
- Undo records so that pages could reach the data file before commit. Rejected: a larger format
  change, and buffering until commit makes them unnecessary.

### Interview questions

1. **What does a crash halfway through a commit leave behind?**
   Some synced records with the more flag and no closing record. The next open cuts them, so none
   of the transaction is replayed and the LSNs are used again.
2. **Why must the closing record be synced before the pool frames change?**
   A dirty frame can be written to the data file by an eviction at any time. If it held a page of
   an unclosed group, a crash would leave part of the transaction in the data file with nothing in
   the log to undo it.
3. **Why does a single change not need the flag?**
   A record without the flag closes its group, so a single change is a closed group of one, the
   same bytes it always had apart from the version.
4. **What happens to an old binary that opens a new log?**
   It reads format version 2 in the header and refuses the log, so it never misreads a group.

### Exercises

1. **Goal:** add a test that a transaction of exactly two records survives a drop of the store
   handle without close and is replayed whole at the next open.
   **Files:** a test file of your own in `tests/m10_txn`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M10_' --output-on-failure`
   Done when every `M10_` test passes.
2. **Goal:** make `WriteAheadLog::open` report the LSN of the first cut record of an open group,
   and test it with a log you build byte by byte.
   **Files:** `src/storage/wal.h`, `src/storage/wal.cpp` and a test file of your own in
   `tests/m10_txn`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M10_WalGroup' --output-on-failure`
   Done when every `WalGroup` test passes.

## Part 2: Optimistic serializable commits

### How it works here

`DurableNetwork::begin` returns a `Transaction` that records the network's write version. Every
committed change bumps that version under the network's latch held alone: `addUser`,
`addFriendship`, `removeFriendship`, `replaceWith` and a transaction's commit. The transaction's
`addUser`, `addFriendship` and `removeFriendship` only queue a change, after the checks the direct
call would make, against the committed state plus the changes queued before it, with the same
messages. Reads made while a transaction is open see the committed state only.

`commit` takes the network's latch alone. If the version moved since begin it returns `Conflict`
with nothing written. Otherwise it hands the queued changes to `DurableStore::applyBatch`, applies
them to the in-memory `Network` in order once the store returned Ok, and, when it wrote at least
one change, bumps the version.
`rollback`, or dropping an open transaction, discards the queue.

`applyBatch` checks every change against the state the earlier ones leave before it touches a
page, then builds them all in one exclusive hold of the store latch. Page allocation is deferred:
the op hands out a scratch page with the id the file's next allocation will give and takes the pool
frame only after the closing record is synced. A transaction that fails before it writes, for a bad
change or for touching more pages than its pools can pin, gets the in-memory index copy taken at
its start back and leaves the store usable.

### Why this way

No latch may be held between two network requests: one idle client would block every writer.
Buffering the changes until commit holds nothing in between. A store-wide version check makes each
committed transaction act as if it ran alone at its commit point, which is serializable. The cost
is that any concurrent write aborts an open transaction, which the README states as a limit.

A transaction may pin at most the pool's frames minus `kTxnFrameReserve` pages of each pool, because
its build pins every page it touches and each read inside the build pins one more frame at a time.
Deferring new pages means a refused transaction leaves no allocated page behind, so no failure
before the first log write has to poison the store.

### Alternatives considered

- Pessimistic transactions holding the write latch across requests, with an undo log. Rejected:
  one idle client blocks every reader and writer, and undo needs a larger format change.
- Per-user or per-page versions in place of one store-wide version. Rejected: finer
  conflicts need a read set and its checks, while one writer at a time already serializes commits.
- Poisoning the store when a transaction fails before writing, as a failed single change does.
  Rejected: a too-large transaction from one client must not stop the server for everyone.

### Interview questions

1. **Why is a commit refused when another change committed after begin, even one on other users?**
   The check is one store-wide version, so it cannot tell which users a change touched. That is
   coarse but always safe: no committed transaction ever saw a state that changed under it.
2. **What isolation level is this?**
   Serializable: every committed transaction is equivalent to running alone at its commit point,
   because its commit fails if anything committed since its begin.
3. **Why does a failed transaction not poison the store?**
   Everything it changed before the first log write is in-memory index state, restored from the
   copy taken at its start, and its new pages were never allocated in the pools.
4. **Can two transactions be open at once?**
   Yes. Only their commits serialize: once one commits at least one change, the other gets
   `Conflict` at its commit.

### Exercises

1. **Goal:** add a `Transaction` test where two transactions open at once both queue changes, the
   first commits and the second gets `Conflict` with the network unchanged by it.
   **Files:** a test file of your own in `tests/m10_txn`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M10_TxnNetwork' --output-on-failure`
   Done when every `TxnNetwork` test passes.
2. **Goal:** add a test that a transaction refused for its page cap leaves `verifyIndex` Ok and a
   reopened store equal to the one before it.
   **Files:** a test file of your own in `tests/m10_txn`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M10_TxnStore' --output-on-failure`
   Done when every `TxnStore` test passes.

## Part 3: Transactions over the shell and the server

### How it works here

`tools/cli/txn_shell.h` holds `TxnState`, the open transaction of one shell or one connection, and
`runTxnLine`, which handles `begin`, `commit`, `rollback` and, while a transaction is open,
`add-user`, `add-friend` and `remove-friend`. Queued changes print `queued add-user id=<id>`,
`queued add-friend a=<a> b=<b>` or `queued remove-friend a=<a> b=<b>`; `commit` prints
`committed changes=<n>` and `rollback` prints `rolled back changes=<n>`. Every other line runs as a
normal command. `graphstore shell` rolls an open transaction back at the end of its input and says
so on stderr.

`Server::converse` keeps one `TxnState` per connection and drops it when the connection ends for
any reason, which rolls an open transaction back. `begin` and queued changes take the server gate
shared because they only read; `commit` and `rollback` take it alone, like every change.

`tools/txn_crash/txn_kill9_loop.sh` runs `graphstore_txn_crash run`, which commits seeded
transactions and prints a line after each, kills it with `kill -9` at a seeded moment and checks
with `graphstore_txn_crash verify` that every acknowledged transaction is wholly there and the one
in flight is wholly there or wholly absent.

### Why this way

One `Session` is shared by every connection of the server, so per-connection state cannot live in
it, and a locked test builds `Session` with a fixed list of fields. One helper shared by the shell
and the server keeps the two surfaces identical, as the commands already are.

Dropping the transaction with the connection means a client that disappears never leaves a half
transaction behind, and since a transaction holds no latch, dropping it needs no cleanup.

### Alternatives considered

- Transaction state in `cli::Session`. Rejected: shared by every connection, and a field there
  breaks the locked server test's `-Werror` build.
- A transaction that survives a reconnect, named by an id. Rejected: it would need a timeout and a
  table of open transactions for clients that never return.
- Taking the gate alone for queued changes too. Rejected: they read only committed state, and
  holding it alone would block other readers for nothing.

### Interview questions

1. **What does another connection see while a transaction is open?**
   Only committed state: queued changes are in the transaction's own memory, so `stats` on another
   connection shows none of them until the commit.
2. **What happens to an open transaction when the client disconnects?**
   The connection's `TxnState` is destroyed with the connection, which drops the queued changes.
   Nothing was written, so nothing has to be undone.
3. **How does the kill -9 loop tell an acknowledged transaction from one in flight?**
   `graphstore_txn_crash run` prints its line only after the commit returned, which is after the
   closing record is synced. Every transaction up to the last printed one must be whole; only the
   next one may be absent.
4. **Why does a queued change get the same error as the direct command?**
   `runTxnLine` parses arguments with the helpers the direct commands use and the transaction
   checks with the same messages, so a script sees the same refusals inside and outside a
   transaction.

### Exercises

1. **Goal:** add a shell smoke where `rollback` after two queued changes prints
   `rolled back changes=2` and `stats` shows the store unchanged.
   **Files:** `tests/m10_txn/CMakeLists.txt`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M10_shell' --output-on-failure`
   Done when every `M10_shell` smoke, yours included, passes.
2. **Goal:** add a server test where a connection closed by the idle timeout with an open
   transaction leaves the store unchanged.
   **Files:** a test file of your own in `tests/m10_txn`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M10_TxnServer' --output-on-failure`
   Done when every `TxnServer` test passes.
