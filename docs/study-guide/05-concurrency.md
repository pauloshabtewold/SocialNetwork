# GraphStore study guide, part 5: concurrency

This guide covers milestone 5: safe use of one durable store from several threads. Each part says
how the code works, why it was built that way, what else was considered, likely interview
questions with answers, and exercises to code yourself. Run the quickstart in the README first, so
a configured `build` directory exists before you try the Check commands. Tests you write go in
files of your own under `tests/storage`; the glob there picks them up. Measured results are in
[docs/measurements.md](../measurements.md).

## Part 1: The store latch and writer preference

### How it works here

`SharedLatch` (`src/storage/shared_latch.h`) is a readers-writer latch built from one
`std::mutex`, one `std::condition_variable`, a reader count, a writer flag and a count of waiting
writers. `lock` raises the waiting count, waits until there is no writer and no reader, then takes
the latch. `lock_shared` waits until there is no active writer and no waiting writer. It works with
`std::unique_lock` and `std::shared_lock`.

`DurableStore` owns one. Lookups, `readAll`, `verifyIndex` and the counters take it shared.
`addUser`, `addFriendship`, `removeFriendship`, `replaceAll`, `checkpoint` and `close` take it
alone for the whole call, including the log sync. Milestones 10 and 11 add `applyBatch`,
`applyShipped` and `installSnapshot`, which take it alone, and `snapshotData`, which takes it
shared. A reader therefore sees the store before or
after a mutation, never in the middle. The latch is not reentrant, so no method that holds it
calls another that takes it; `close` calls `checkpointUnlocked`.

`DurableNetwork` (`src/db/durable_network.h`) has a second latch above the store's. A mutation
holds it alone while it reads the next id, calls the store and updates the in-memory `Network`, so
two threads cannot get the same new id. `numUsers`, `shortestPath`, `distanceUser`,
`suggestFriends` and `groups` hold it shared. `findUser`, `friendsOf`, `isFriend` and
`verifyIndex` skip it and go to the store.

The full lock order is: `DurableNetwork` latch, store latch, one buffer pool mutex, log mutex.

### Why this way

The workload to protect is mostly reads, and reads do not change the store, so they can share.
Writers are rarer but must not wait forever behind a stream of overlapping readers. The C++
standard leaves the preference of `std::shared_mutex` to the implementation, and glibc's default
rwlock prefers readers, so the engine states its own rule. The price is the reverse case: writers
that arrive back to back can hold readers off.

One latch for a whole mutation is easy to reason about. The log, the data pages, the index pages
and the in-memory location map change together, and no reader can observe a partial split or a
half-moved record.

The `DurableNetwork` queries are wrappers, not a `Network&` handed out under a shared latch,
because a caller holding the reference could change the graph while others read it. `network()`
still exists for code that runs on one thread.

One visible effect of two latches: a store lookup can see a change a moment before the graph
queries do, between the store call returning and the `Network` update finishing.

### Alternatives considered

- One global `std::mutex`. Simpler, and readers would never run in parallel.
- `std::shared_mutex`. Less code, but the starvation behavior would depend on the platform.
- A fair, queued latch. Neither side starves, at the cost of more state and wakeup logic.
- Page-level latch coupling, B-link trees or lock-free trees. Writers and readers could overlap
  inside a tree, but splits, the record pages and the single log would all need new protocols.
- Concurrent writers with group commit. It would let several changes share one sync. It needs
  page-level write conflicts handled first.

### Interview questions

1. **What does writer preference mean in your latch, and what can it starve?**
   A new reader waits whenever a writer is active or waiting. Looping readers cannot starve a
   writer, but a continuous stream of writers can starve readers.
2. **Why does `unlock` call `notify_all` rather than `notify_one`?**
   Readers and writers wait on one condition variable. A single wakeup could land on a reader that
   still has to wait for a queued writer, and the writer would sleep on.
3. **Why can a thread not take the latch shared twice?**
   If a writer starts waiting between the two calls, the second call blocks behind it, and the
   writer waits for the first hold to end. That is a deadlock.
4. **Do lookups wait for a disk sync?**
   Yes, when a mutation is running. The writer keeps the latch until its log record is durable.
   This is the main cost of the design.
5. **How do two threads calling `addUser` get different ids?**
   The `DurableNetwork` latch is held alone from reading `numUsers` until the new user is in the
   `Network`, so the second thread reads the raised count.

### Exercises

1. **Goal:** add a test that two threads calling `lock` in a loop are never both inside, by
   counting with a `std::atomic`.
   **Files:** a test file of your own in `tests/storage`, suite `SharedLatch`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R SharedLatch --output-on-failure`
   Done when every `SharedLatch` test passes.
2. **Goal:** add `try_lock_shared`, which refuses while a writer is active or waiting, and test
   both refusals.
   **Files:** `src/storage/shared_latch.h`, `src/storage/shared_latch.cpp` and a test file of your
   own, suite `SharedLatch`.
   **Check:** `cmake --build build -j2 && build/tests/storage/graphstore_storage_tests --gtest_filter='SharedLatch.*'`
   Done when every `SharedLatch` test passes.
3. **Goal:** add a test where readers call `friendsOf` while one thread adds and removes a single
   friendship, and each answer matches the state before or after.
   **Files:** a test file of your own in `tests/storage`, suite `DurableStoreConcurrency`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R DurableStoreConcurrency --output-on-failure`
   Done when every `DurableStoreConcurrency` test passes.

## Part 2: Buffer pool latching, loading frames and the log

### How it works here

Readers that share the store latch still change shared state: the buffer pool. Each `BufferPool`
(`src/storage/buffer_pool.h`) has one mutex over its page table, frame metadata, LRU list, free
list, log pointer and counters.

On a miss, `fetchPage` claims a frame, maps the page to it, pins it, marks it `loading` and
releases the mutex. The `pread` and CRC32 check run unlocked. The thread then retakes the mutex,
clears the mark and wakes waiters on a condition variable. A second fetch of the same page finds it
loading and waits without taking a pin, then looks the page up again. If the read failed, the frame
goes back to the free list and the waiter tries its own read, so each caller gets the error.

With every frame pinned, a fetch returns `PoolFull` at once. A dirty victim is written back with
the mutex held, after the log is made durable up to its page LSN.

`WriteAheadLog` (`src/storage/wal.cpp`) guards its fields with a mutex. `append` holds it from
reading the next LSN until the end offset moves, so two appends cannot take one LSN or one offset.
`flushTo` reads the target, the last LSN appended so far, releases the mutex, syncs, then raises
`durableLsn` to that target. A record appended during the sync is not reported durable.

Two smaller points: `DiskManager` keeps its page count in a `std::atomic`, and `errnoText` uses
`std::generic_category().message` because `std::strerror` may return a buffer shared between
threads.

### Why this way

Holding the pool mutex over a disk read would make every reader queue behind every miss. The
loading mark keeps the frame safe while unlocked: it is pinned, so no one evicts it, and its bytes
are written by one thread only. Retaking the mutex publishes those bytes to later readers.

Write-back stays under the mutex because dirty frames exist only between a write and the next
checkpoint, so it is the rarer path and not worth a second in-between frame state.

The `flushTo` target is the group commit rule: one sync covers every record appended before it
began. Writes are serialized, so the engine does not batch commits; the rule keeps
`durableLsn` honest when an append and a sync overlap.

### Alternatives considered

- A pool mutex held over the disk read. Correct and short, but it serializes misses.
- A latch per frame, or a partitioned page table. Less contention, more states and lock order
  rules. No measurement here shows the pool mutex to be the limit.
- Waiting for a free frame, with no `PoolFull`. It adds an unbounded wait and can deadlock a
  thread that holds a pin while it waits.
- Syncing with the log mutex held. Simpler, but `nextLsn` and `append` would stall for the sync.
- `strerror_r`. Its signature differs between glibc and POSIX; the standard category call does not.

### Interview questions

1. **Two threads miss on the same page at once. How many disk reads happen?**
   One. The first installs a loading frame, the second finds it, waits and then hits. If the read
   fails, the second reads for itself.
2. **Why does a waiting fetch hold no pin?**
   A failed load then has only the loader's pin to undo, and the frame can be freed safely.
3. **How can a reader end up writing to disk?**
   Its miss may need a frame whose page is dirty from an earlier mutation. It flushes the log as
   far as that page needs, then writes the page, under the pool mutex. Committed pages carry an LSN
   the log has already made durable, so in practice this flush syncs nothing; the rule keeps it
   correct when it does.
4. **Why must `flushTo` read its target before the sync?**
   A record appended while the sync runs may not be covered by it. Reporting `nextLsn` afterwards
   could call an unsynced record durable and break log before data.
5. **What happens when a small pool meets many readers?**
   A read pins one frame at a time and `verifyIndex` two. If every frame is pinned, the next fetch
   gets `PoolFull`, and the store stays usable.

### Exercises

1. **Goal:** add a test where two threads fetch two different cold pages, and `stats()` shows two
   misses and two disk reads.
   **Files:** a test file of your own in `tests/storage`, suite `BufferPoolConcurrency`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R BufferPoolConcurrency --output-on-failure`
   Done when every `BufferPoolConcurrency` test passes.
2. **Goal:** add `loadWaits` to `Stats`, counting fetches that waited for a loading frame, and test
   that it stays zero on one thread.
   **Files:** `src/storage/buffer_pool.h`, `src/storage/buffer_pool.cpp` and a test file of your
   own, suite `BufferPoolConcurrency`.
   **Check:** `cmake --build build -j2 && build/tests/storage/graphstore_storage_tests --gtest_filter='BufferPoolConcurrency.*'`
   Done when every `BufferPoolConcurrency` test passes.
3. **Goal:** add a test where one thread appends while another calls `flushTo`, and `durableLsn`
   stays below `nextLsn` and never goes down.
   **Files:** a test file of your own in `tests/storage`, suite `WalConcurrency`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R WalConcurrency --output-on-failure`
   Done when every `WalConcurrency` test passes.

## Part 3: Proving it with ThreadSanitizer, kill -9 and read speed

### How it works here

`tools/ci/tsan_suite.sh` configures a Debug build with `GRAPHSTORE_SANITIZE=thread` in its own
directory, builds it, runs the ctest suite with `halt_on_error=1` and prints the pass line and a
count of ThreadSanitizer warnings. The count covers the output of every test except the canary. The
run leaves out one test, the milestone 5 docs check of the raw measurement files, because it reads
`docs/measurements/m5-tsan-suite.txt`, which the suite is still writing. The script refuses a directory configured for another sanitizer. No
suppression file is used.

The canary (`tests/tsan/tsan_canary.cpp`) has two threads increment a plain `int`. Its test passes
only when the output holds a data race report, and it is registered only in a thread-sanitizer
build.

The kill -9 harness (`tools/crash/crash_threads.cpp`, driven by `kill9_threads_loop.sh`) runs
writer and reader threads on one `DurableNetwork`. Each writer logs an attempt before the call and
a confirmation after it, in its own file. Only writer 0 adds users, and writer t changes only pairs
(a, b) with (a + b) mod W equal to t, for W writers. Readers check that `findUser` returns the id
asked for, that `friendsOf` is strictly ascending with known ids, and at intervals that
`verifyIndex` passes. After the kill, `verify-threads` settles each log's pending attempt on its
own, merges the confirmed changes, compares that exactly with the store and checks the index.

`graphstore_read_threads` (`tools/lookup/read_threads_bench.cpp`) answers one seeded set of index
lookups with 1, 2, 4 and 8 threads and checks that all four give the same sum of answer hashes.

### Why this way

A test that passes under threads says little, since a race may not show in that run.
ThreadSanitizer reports unsynchronized accesses it observes even when the result came out right. It
still sees only the paths the tests execute, so it is evidence, not proof of absence. A suppression
would hide exactly what the run is for. The canary guards against a silent miss, such as a build
where the flag never reached the compiler.

The warning count reads ctest's `LastTest.log` (in the build directory's Testing folder) rather than
the console log, because `--output-on-failure` prints only failing tests. Some tests are judged by their output and ignore
the exit status, so a report inside a passing test would otherwise go unseen.

Splitting pairs between writers makes the logs independent: confirmed changes from different logs
commute, and each log has at most one attempt in flight. No shared, ordered log is needed to know
the expected state.

In the measured run, 8 threads were slower than 4 on a machine with 4 performance and 4 efficiency
cores that was also doing other work. The cause was not isolated. See
[docs/measurements.md](../measurements.md) for the numbers.

### Alternatives considered

- Running AddressSanitizer and ThreadSanitizer in one build. Clang rejects the combination.
- Suppressions for noisy reports. Rejected: a report is a bug to fix until shown otherwise.
- Repeating stress tests without a sanitizer. It finds races only when they corrupt something.
- One shared operations log for all writers. Its own lock would order the writers and hide
  interleavings.
- Model checking or a deterministic scheduler. Stronger coverage of interleavings, but it needs a
  framework or a rewrite of the synchronization layer.

### Interview questions

1. **What does a clean ThreadSanitizer run show?**
   No data race was observed on the code paths and interleavings that ran. It says nothing about
   untested paths, and it is not a check of logic errors such as a stale read between two calls.
2. **Why keep a test with a deliberate race?**
   Zero warnings is also what you get when the sanitizer is off. The canary tells the two apart.
3. **How do you verify recovery when you do not know the order in which writers committed?**
   Writers touch disjoint pairs, so their confirmed changes commute. Only one writer adds users,
   so ids are predictable.
4. **Why are most in-flight attempts found absent?**
   The store writes one change at a time. At the kill, the other writers have logged an attempt
   but are still waiting for the latch.
5. **What does kill -9 not test?**
   Power loss. The operating system's cache survives a killed process, so a missing sync would not
   necessarily show.

### Exercises

1. **Goal:** make each reader also call `findUser` with `LookupPath::Scan` and report a mismatch if
   the id differs.
   **Files:** `tools/crash/crash_threads.cpp`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M-003-S3-dsru_writeThreadsSmoke --output-on-failure`
   Done when the smoke test passes.
2. **Goal:** add a test where one thread adds friendships while another calls `shortestPath`, and
   every non-empty path starts and ends at the ids asked for.
   **Files:** a test file of your own in `tests/storage`, suite `DurableNetworkConcurrency`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R DurableNetworkConcurrency --output-on-failure`
   Done when every `DurableNetworkConcurrency` test passes.
3. **Goal:** add an `info hardware_threads=` line to the read speed program's `info` output, from
   `std::thread::hardware_concurrency`.
   **Files:** `tools/lookup/read_threads_bench.cpp`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M-003-S1-dsru_readThreadsTimeSmoke --output-on-failure`
   Done when the smoke test passes.
