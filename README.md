# GraphStore

GraphStore is a small graph engine in C++20 that is growing into a graph database with its own
storage engine. It has no Qt front end, and the GitHub repo keeps the name SocialNetwork.
Users, friendships and posts live in an in-memory graph today; the interesting part is
`Network`, which answers reachability, distance, community and recommendation queries over it.

## Quickstart

Needs CMake 3.24 or newer, Ninja and a C++20 compiler (Apple clang or gcc). CMake fetches
GoogleTest for the tests at configure time; the engine itself uses only the C++ standard
library and POSIX calls of the operating system (`open`, `pread`, `pwrite`, `fsync`, `fcntl`).
From a clean clone:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

## The graph engine

`src/graph/network.h` / `src/graph/network.cpp` own the graph. Users are stored in a `users_` vector and each
`User` carries its own adjacency list, so a user id is an index and traversal is a walk over
neighbour ids.

**`shortestPath(from, to)` - breadth-first search.** A queue plus a `visited` vector, with a
`prev` predecessor array recorded as the frontier expands. On reaching the target it walks
`prev` backwards to `from` and reverses, so the return value is the path itself rather than
just its length. BFS rather than DFS because the graph is unweighted, where the first time a
node is reached is already the shortest way to reach it.

**`dfs(id, visited)` - iterative depth-first traversal.** An explicit `std::stack` rather than
recursion, so depth is bounded by heap rather than by the call stack. Marks on push instead of
on pop, which keeps a node from being queued twice by two different neighbours. Returns every
node reachable from the start - that is, one connected component.

**`groups()` - connected components.** Sweeps every id, and each time it finds an unvisited one
runs `dfs` from there and collects the component. The shared `visited` vector across calls is
what makes the whole sweep linear in nodes and edges rather than quadratic.

**`distanceUser(from, to, distance)` - degree of separation.** Finds a user exactly `distance`
hops away by running `shortestPath` to each candidate and testing the path length. Sets `to` to
`-1` when nobody sits at that distance.

**`suggestFriends(who, score)` - friend recommendation.** Considers only users at distance
exactly 2 - friends of friends, never someone already a friend - and scores each by how many
connections they share with `who`. The highest scorer wins, with `score` returned by reference
so the caller can show the strength of the suggestion, not just the name.

## Layout

```
CMakeLists.txt        top-level build: C++20, options, subdirectories
cmake/                shared build helpers (warnings, sanitizer flags)
src/graph/            graph engine library graphstore_graph: Network, User, Post, IncomingPost
src/storage/          page store library graphstore_storage: pages, buffer pool, records,
                      write-ahead log, recovery, B+ tree index and durable store
src/db/               library graphstore_db: saves and loads a Network through the page store;
                      DurableNetwork keeps one in a durable store
tests/                GoogleTest suites, test data, sanitizer canaries, include and docs checks
tests/storage/        GoogleTest suites for the page store (graphstore_storage_tests)
tools/ci/             check_std_only.sh, which fails on includes outside the standard library
                      and its POSIX allow-list; tsan_suite.sh, which runs the tests under
                      ThreadSanitizer
tools/crash/          graphstore_crash, the kill -9 harness, and the scripts that drive it
tools/lookup/         graphstore_lookup, which times lookups with and without the index, and
                      graphstore_read_threads, which times them from several threads
.github/              GitHub Actions workflow: ASan and UBSan job, gcc Release job
docs/study-guide/     study guide, one file per part
docs/measurements.md  measured results, with the raw output in docs/measurements/
```

Removed and kept in git history: the Qt app (main.cpp, socialnetworkwindow.h, socialnetworkwindow.cpp, socialnetwork.ui), network.pro, network_en_US.ts and the old console program social_network.cpp.

## Persistence

Only users and friendships are written to disk, by three paths:

- Text: `Network::writeUsers` saves them to a plain text file, rewritten in place, and
  `Network::readUsers` loads them back with every field intact.
- Snapshot: `graphstore::saveUsersToStore` writes the whole store as checksummed pages to a
  temporary file, syncs it and renames it over the old one, so the path names either the old
  store or the new one. `graphstore::loadUsersFromStore` reads it back.
- Durable: `graphstore::DurableNetwork` (`src/db/durable_network.h`) changes the store one
  operation at a time through a write-ahead log. `addUser`, `addFriendship` and
  `removeFriendship` return success only after the log record is synced, and opening the store
  replays the log. `replaceWith` swaps the whole store for another `Network` as a fresh
  snapshot.

The durable path is tested by killing a real writer process: `tools/crash/kill9_loop.sh` stops
`graphstore_crash` with `kill -9` at seeded random moments and then verifies that every
confirmed change is still there and that the index agrees with the records. The change in flight
at the kill may be present or absent.
[src/storage/README.md](src/storage/README.md) describes the on-disk side.

Posts stay on the text path and are not saved: `readPosts`
loads a posts file, but `addPost` changes memory only and there is no `writePosts`, so a post
created with `addPost` during a session is gone after a restart.

### The B+ tree index

A durable store keeps an index in a second file, `<store>.idx`. Its pages are logged in the same
write-ahead log record as the data pages of each change, so both survive a crash together or not at
all. The index is derived from the records: opening the store rebuilds it when the file is missing,
as for a store written by an earlier milestone, or was written for other records. A damaged index
page is reported as an error and is not rebuilt over.

```
change --> one record in <store>.wal --+--> data pages  --> <store>
                                       +--> index pages --> <store>.idx

lookup --+--> LookupPath::Index --> B+ tree in <store>.idx
         +--> LookupPath::Scan  --> record pages in <store>
```

`findUser`, `friendsOf` and `isFriend` take either path and give the same answers.

Design choices:

- Two trees. The users tree maps a user id to the page and slot of its record. The friendships
  tree holds (user id, friend id) keys and nothing else, so the friends of one user are one key
  range.
- A separate file, so the data file keeps the format of earlier milestones.
- A fixed limit on the pages one change may log (`kMaxDataImages` and `kMaxIndexImages`).
- Removal takes a key out of its leaf and never merges nodes.

## Concurrency

One `DurableStore` or `DurableNetwork` can be shared by several threads. It runs many readers or
one writer. The store latch (`src/storage/shared_latch.h`) prefers writers: once a writer is
waiting, new readers queue behind it. A writer keeps the latch for the whole change, log sync
included.

Below the store latch, each buffer pool has its own mutex. A miss marks a frame as loading and
reads the page with the mutex released, so other readers keep going. The write-ahead log has a
mutex too, released during the sync. Locks are always taken in one order: store latch, then one
pool mutex, then the log mutex.

`DurableNetwork` puts its own latch above the store's. Each change holds it alone across the store
write and the in-memory update, and the queries `numUsers`, `shortestPath`, `distanceUser`,
`suggestFriends` and `groups` hold it shared, so they run in parallel.

Two checks back this up. The tests run under ThreadSanitizer, next to a canary with a deliberate
data race that proves the tool is on. A second harness kills a process with `kill -9` while
several writer and reader threads work, then verifies every confirmed change.
[Part 5 of the study guide](docs/study-guide/05-concurrency.md) explains the design, and
[docs/measurements.md](docs/measurements.md) has the runs.

## Roadmap

Each milestone is built, tested in CI and merged to `main` before the next one starts.

1. Modern base (done): C++20, CMake, `std::unique_ptr` ownership, GoogleTest tests for the graph
   behavior, GitHub Actions with AddressSanitizer and UndefinedBehaviorSanitizer.
2. Storage engine (done): a library with no Qt and no third-party code, fixed-size pages on disk with
   checksums, and a memory cache with a size limit.
3. Write-ahead log and crash recovery (done): a change confirmed by the durable store survives a
   crash of the process.
4. B+ tree index on disk for looking up users and friendships (done): lookups through the index or
   by scanning, explained in [part 4 of the study guide](docs/study-guide/04-btree-index.md).
5. Concurrency (done): safe use from several threads at once, tested with ThreadSanitizer,
   explained in [part 5 of the study guide](docs/study-guide/05-concurrency.md).
6. Benchmarks and a command-line tool with an interactive shell to load data, add users and
   friendships, and run shortest path, groups, suggestions and stats. This shell is the demo.

No performance numbers are published in this README. Lookup times with and without the index,
read speed from several threads, recovery time and the kill -9 loop results, with the machine, the
commands and the raw output, are in [docs/measurements.md](docs/measurements.md). Benchmarks are
milestone 6.

## Limits

- no GUI (the original Qt app is kept in git history)
- no networking: GraphStore is an in-process C++ library, not a server
- no query language: queries are C++ function calls
- no replication
- no multi-step transactions
- until milestone 3 a save that failed or was interrupted could lose the previous store file;
  the atomic save fixed that
- power loss is not tested; durability against it rests on the documented behavior of
  `F_FULLFSYNC` (macOS) and `fdatasync` (Linux)
- the guarantee covers a process that crashes (`kill -9`), not damage to the disk. If the log
  bytes after the last valid record are longer than the largest record, or hold a later record
  with a valid CRC32 and a higher LSN, the store refuses to open with `Corruption` and leaves the
  log unchanged; there is no repair tool. Otherwise those bytes count as a torn tail and are cut
- one process per durable store, with one open handle
- one writer at a time: writes do not run in parallel, and lookups wait while a write and its log
  sync finish. Writers that arrive back to back can keep readers waiting
- a reader that finds every buffer pool frame pinned gets `PoolFull` at once instead of waiting
- `DurableNetwork::network()` is for single-threaded use only; other threads must use the query
  methods
- CI does not run ThreadSanitizer yet. It runs locally through `tools/ci/tsan_suite.sh`; a CI job
  is pending approval
- `saveUsers` and `saveUsersToStore` refuse a store that has a write-ahead log; change it
  through the durable store
- after a durable removal the order of a user's friends may differ
- emptied friend pages are not reused across the file: new friendships go only to the last
  non-empty friend page or after it, and removals do not shrink the file
- the durable store adds users and adds or removes friendships; it has no per-user edit or
  delete, though `replaceWith` replaces the whole store
- index leaves are never merged: a leaf emptied by removals stays in `<store>.idx`
- the index has a height cap, `kMaxIndexHeight`: an insert that could push a tree past it is
  refused before anything is written, as is a `replaceWith` whose index would be taller than the
  cap
- opening a store still reads every record, and writes still use an in-memory map of friendship
  record locations
- an index is matched to its records by the log position, the record counts and a sum of hashes of
  the indexed entries, so an index for other records whose sum happens to match would be accepted
  at open; `verifyIndex` compares key by key
- the lookup program's exit for disagreeing answers has no test
- `displayPosts` accepts a `showOnlyPublic` flag but ignores it, so private posts are listed too

## More

- [Study guide, part 1: modern base](docs/study-guide/01-modern-base.md)
- [Study guide, part 2: storage engine](docs/study-guide/02-storage-engine.md)
- [Study guide, part 3: write-ahead log and crash recovery](docs/study-guide/03-wal-recovery.md)
- [Study guide, part 4: B+ tree index](docs/study-guide/04-btree-index.md)
- [Study guide, part 5: concurrency](docs/study-guide/05-concurrency.md)
- [Measurements](docs/measurements.md)
- [Storage engine notes](src/storage/README.md)
- [Security policy](SECURITY.md)
