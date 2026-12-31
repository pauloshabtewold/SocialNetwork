# GraphStore

## What it is

GraphStore is a small graph database in C++20. It keeps users and friendships in its own paged
storage engine with checksummed pages and a buffer pool. Adding a user and adding or removing a
friendship are made durable through a write-ahead log that survives `kill -9`; `load` replaces the
whole store with an atomic snapshot, a synced temporary file renamed over the old one. It finds
users and friendships through an on-disk B+ tree index, and several threads can share one store:
reads run in parallel with each other, while a change holds the store alone. Several changes can be
committed as one transaction. Posts are not stored.
A command-line tool, `graphstore`, loads data and runs graph queries, one command at a time or in
an interactive shell. A small TCP server, `graphstore_server`, serves a store to other processes
with its own length-prefixed protocol; it can feed read-only followers, require a token and, in an
opt-in build, serve TLS. The engine uses only the C++ standard library and the
operating system. The project and its GitHub repo are named graphstore
([github.com/pauloshabtewold/graphstore](https://github.com/pauloshabtewold/graphstore)).

## Architecture

```
  graphstore_client, graphstore_loadgen
              |  GSP1 frames over TCP
              v
  graphstore_server   graphstore (tools/cli)   bench programs and scripts
  (tools/server):     one command or a shell   (tools/bench, tools/lookup,
  server gate, one                             tools/crash)
  thread per client
              |                |                    |
              +----------------+--------------------+
                               |
                               v
              DurableNetwork (src/db): ids, latch, durable changes
                    |                              |
                    v                              v
     Network (src/graph)                DurableStore (src/storage)
     in-memory graph and queries:       store latch, records, recovery
     shortest path, groups,                 |           |           |
     suggestions, distance                  v           v           v
                                       data buffer   write-ahead  index buffer
                                       pool          log          pool, B+ trees
                                            |           |           |
                                            v           v           v
                                         <store>   <store>.wal  <store>.idx
```

A change goes to the store first and is synced there, as one log record (a group of records for a
transaction) or, for `load`, as a snapshot, and only then reaches the in-memory `Network`, so a confirmed change is on disk. Graph queries run on the `Network`; lookups by id read
the store's pages through the index or by scanning the records.

## Quickstart

Needs CMake 3.24 or newer, Ninja and a C++20 compiler (Apple clang or gcc). CMake fetches
GoogleTest for the tests at configure time; the engine itself uses only the C++ standard
library and POSIX file calls of the operating system, such as `open`, `pread`, `pwrite`,
`fsync`, `fcntl`, `flock` and `rename`.
From a clean clone:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

Then load the sample users into a store and query it:

```bash
build/tools/cli/graphstore load demo.gsdb tests/data/small_users.txt
build/tools/cli/graphstore path demo.gsdb 0 4
build/tools/cli/graphstore generate random.txt --users 9 --friendships 8 --seed 7
build/tools/cli/graphstore shell demo.gsdb
```

A short shell session on `demo.gsdb`:

```
graphstore> path 0 4
path from=0 to=4 hops=2 ids=0,2,4
graphstore> suggest 0
suggest who=0 score=2 ids=3
graphstore> groups
groups count=3 largest=6
graphstore> add-friend 0 8
added friendship a=0 b=8
graphstore> quit
```

## Command-line tool

`graphstore` (`tools/cli`) drives `DurableNetwork`. The mode comes first and the store second:

- `graphstore info` prints the build: compiler, build type, sanitizers and NDEBUG.
- `graphstore generate <users-file> --users N --friendships M --seed S` writes a users file in the
  original text format, drawn from the seed exactly as the benchmark programs draw their data, and
  reads it back before it reports success.
- `graphstore <command> <store> [args]` opens the store, runs one command and closes it.
- `graphstore shell <store>` opens the store and reads commands from stdin, one per line, without
  the store word. Blank lines and lines starting with `#` are skipped, `quit` or `exit` ends the
  session, and the store is closed at the end of input too.

Commands: `load <users-file> [--replace]`, `add-user <name...> <birth-year> <zip>`,
`add-friend <a> <b>`, `remove-friend <a> <b>`, `path <from> <to>`, `distance <from> <distance>`,
`groups [--list]`, `suggest <who>`, `friends <id> [--scan]`, `user <id> [--scan]`, `stats`,
`verify`, `checkpoint` and `help`. Each answer is one line of `key=value` fields, id lists are
joined with commas, `none` stands for no answer and a user's name is always the last field.

- `load` reads the file with `Network::readUsers`. A file it reports any problem for is refused
  whole, with every `<file>:<line>:` diagnostic on stderr, and the store is left as it was. A store
  that already holds users is replaced only with `--replace`.
- An `added` or `removed` line is printed only after the store confirmed the change, and stdout is
  flushed after every command, so each printed line is a change that survives `kill -9`.
- Every user id is checked first, so a typo gets `unknown user <id>`, not an empty answer.
- In the shell a failed command prints `error <command>: <reason>` on stderr and the session goes
  on.

Exit codes: 0 done; 1 a shell session in which a command failed; 2 usage or a bad argument; 3 a
users file with problems; 4 a store error, including a refusal by the store such as a friendship
that already exists. One process opens a store at a time: a second `graphstore` on a store a shell
holds exits with 4 and names the store.

## Server

`graphstore_server` (`tools/server`) opens one store and serves it over TCP:

- `graphstore_server <store> [--host H] [--port P] [--max-connections N] [--idle-timeout S]
  [--checkpoint-records C]` (defaults and ranges in tools/server/README.md) refuses a missing store
  or a lost data file with the CLI's messages, then listens on the loopback address by default.
  With the default port the kernel picks a free one, and the server prints it on one `listening`
  line before it answers anyone.
- `graphstore_client [--host H] --port P <command> [args]` sends one command and prints exactly
  what `graphstore <command> <store> [args]` prints, with the same exit code. It joins its
  arguments with spaces and the server splits the line again, so an argument arrives as several
  words when it holds whitespace: a name in `add-user` still matches the CLI, but an argument
  with a tab or carriage return, which the CLI refuses, or a number argument holding a space does
  not. Without a command it reads commands from stdin like `graphstore shell`.
- `graphstore_server <store> --leader` also serves its log to followers, and
  `graphstore_server <store> --follow-host H --follow-port P` runs a read-only follower of that
  leader on a store first made with `graphstore load`; both are described in
  [tools/server/README.md](tools/server/README.md). A follower store, one with
  `<store>.replica` beside it, takes no local write: the CLI refuses its writes and `load`, and
  the server refuses to start on it without `--follow-host`.
- `--token-file F` on the server and on `graphstore_client` (`--follow-token-file F` on a
  follower) requires a pre-shared token read from a file, and is refused over plaintext unless
  `--allow-plaintext-auth` is given; in a build configured with `-DGRAPHSTORE_TLS=ON`,
  `--tls-cert` and `--tls-key` serve TLS and `--tls-ca` (`--follow-tls-ca`) checks the server.
- `graphstore_loadgen` drives the server from several connections: timed read and mixed runs, and
  a writer for the `kill -9` loop.

The protocol, GSP1, is described byte for byte in [tools/server/README.md](tools/server/README.md):
the client opens with four magic bytes, and every message after that is a frame of a big-endian
length and a payload. A request is one command line, split on spaces, tabs and carriage returns
as `graphstore shell` splits it, with no quoting; a response carries the exit code, stdout and
stderr together. Each request runs the CLI's command code under a server-wide latch, so a network
answer is the CLI answer for the same words. `load` is refused over the network; load the store
with `graphstore load` before starting the server. A change the server acknowledged is durable,
as a printed `added` line is in the CLI. SIGINT or SIGTERM stops the server: requests in flight
finish and send their answers, the store is closed, and it exits 0.

Exit codes beyond the CLI's: 5 when the server is at its connection cap (busy), 6 for a
connection or protocol error, such as no server at the port, a server that closed mid-answer, a
port that cannot be bound, or stop signals the server cannot block. A failed `poll` on the
server's listening socket exits 4, as a store error does.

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
tests/server_tools/   server protocol and server tests, program smokes and milestone 8 docs checks
tests/m9_hardening/   no-create open and server idle timeout tests and program smokes
tests/m12_auth/       token, TLS and TLS library guard tests and program smokes
tests/m11_repl/       log shipping, follower apply and leader-follower server tests and smokes
tests/m10_txn/        log group, transaction, shell and server transaction tests and smokes
tests/m9_followup/    tests added after milestone review, with tests/m10_followup/,
                      tests/m11_followup/ and tests/m12_followup/
tests/docs_m9_m12/    README checks and the trace of docs/measurements-m9-m12.md to its raw files
tools/ci/             check_std_only.sh, which fails on includes outside the standard library
                      and its POSIX allow-list; tsan_suite.sh, which runs the tests under
                      ThreadSanitizer
tools/cli/            graphstore, the command-line tool and shell
tools/server/         graphstore_server, graphstore_client and graphstore_loadgen over the
                      GSP1 protocol, and the load and kill -9 scripts that drive them
tools/bench/          graphstore_graph_bench, which times graph queries, and the benchmark
                      scripts, with bench_suite.sh running the whole suite
tools/crash/          graphstore_crash, the kill -9 harness, and the scripts that drive it
tools/txn_crash/      graphstore_txn_crash and the transaction kill -9 loop that drives it
tools/lookup/         graphstore_lookup, which times lookups with and without the index, and
                      graphstore_read_threads, which times them from several threads
.github/              GitHub Actions workflows: ci.yml with the ASan and UBSan job, gcc
                      Release job and ThreadSanitizer job; baseline.yml, which builds and
                      tests the opt-in SQLite and map baseline; tls.yml, which builds and
                      tests the opt-in TLS build, plain and under ASan and UBSan;
                      macos.yml, which runs the whole suite on macOS
docs/study-guide/     study guide, one file per part
docs/measurements.md  measured results, with the raw output in docs/measurements/
docs/measurements-m9-m12.md  measured results of the hardening, transaction, replication
                      and security milestones
tools/baseline/       graphstore_baseline, the opt-in unordered_map and SQLite baseline
tools/docs/           readme_numbers.sh, which writes the README numbers block
```

Removed and kept in git history: the Qt app with its qmake and translation files, and the old
console program.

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
  snapshot. `begin` returns a `Transaction` whose `commit` writes all of its changes as one group
  of log records, which a crash leaves whole or absent.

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
Part 5 of the study guide, listed under More, explains the design, and
[docs/measurements.md](docs/measurements.md) has the runs.

## Design choices

- Fixed-size pages, each carrying a CRC32 of its bytes, read through a buffer pool with a size
  limit, so a torn or damaged page is detected and memory use is bounded.
- A redo-only write-ahead log of full page images, synced before a call returns: recovery only
  has to write each logged image over its page, and a change is either wholly there or absent.
- The B+ tree index in its own file, `<store>.idx`, so the data file keeps the format of earlier
  milestones and the index can be rebuilt from the records.
- One writer at a time or many readers, behind a latch that prefers writers, so a stream of
  readers cannot starve a change.
- No third-party code in the engine: the standard library and POSIX calls only, checked by
  `tools/ci/check_std_only.sh`.
- A command-line tool over `DurableNetwork`, not a GUI, so the demo runs the same code the
  tests run, on any terminal, and can be killed with `kill -9` to show recovery.
- Benchmarks that run the real programs and print every raw value with the arguments, the machine
  and the build, not a benchmark library, so each number can be traced to the line and the
  command that produced it.

## Numbers

No performance numbers are published in this README outside the generated block below. The
block is written by `sh tools/docs/readme_numbers.sh --write` and holds the headline values of the
milestone 7 summary table in [docs/measurements.md](docs/measurements.md); its first paragraph
names where each part is copied from. A ctest regenerates the block and checks each value against
its raw file, so a number here cannot drift from its measurement. The read speed with 1 thread
runs first after the load and pays a first-run cost outside the pools, since every row opens a
fresh store and makes about the same disk reads, so its ratio to the 2-thread row is not a
scaling claim.
The SQLite baseline reopen reads the schema and no data pages, so it is not comparable to the
graphstore open rows. The full measured values, with
the raw output, are in [docs/measurements.md](docs/measurements.md).

<!-- BEGIN generated by tools/docs/readme_numbers.sh, do not edit by hand -->

Sources: the machine lines, the suite arguments and each table value are copied byte for byte
from the raw files under docs/measurements/; the release build commands are copied from the
milestone 7 machine and build section of [docs/measurements.md](docs/measurements.md).

Machine and build: the machine lines and the program info lines of
[docs/measurements/m7-after-read-threads.txt](docs/measurements/m7-after-read-threads.txt), copied unedited.

```
Darwin 23.2.0 arm64
Mac14,7
Apple M2
8589934592
8
4
4
14.2.1
info compiler=Apple LLVM 15.0.0 (clang-1500.3.9.4)
info build_type=Release
info sanitizers=none
info ndebug=yes
```

Release build, from the repository root, as the milestone 7 machine and build section of
[docs/measurements.md](docs/measurements.md) records it:

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j2 --target graphstore graphstore_graph_bench graphstore_lookup graphstore_read_threads graphstore_crash graphstore_warm_lookup graphstore_open_time
```

Benchmark suite, from the repository root: `sh tools/bench/m7_suite.sh` followed by the
`args` line of [docs/measurements/m7-after-suite.txt](docs/measurements/m7-after-suite.txt):

```sh
sh tools/bench/m7_suite.sh build-release build-release/m7meas-after build-release/m7out-after --prefix m7-after --users 1000000 --friendships 5000000 --lookups 1000 --warm-lookups 100000 --thread-lookups 30000 --seed 20261225 --recovery-ops 4096 --recovery-repeats 5 --open-repeats 3 --crc-bytes 67108864 --small-users 2000 --small-friendships 10000 --queries 100 --slow-queries 10
```

Each value is the text after `<field>=` on the one line of the raw file that starts with the
line text, copied byte for byte; the unit is the one the field name states.

| measurement | value | unit | raw file | line | field |
| ----------- | ----- | ---- | -------- | ---- | ----- |
| users loaded | 1000000 | count | [m7-after-load.txt](docs/measurements/m7-after-load.txt) | `load file=` | `users` |
| friendships loaded | 5000000 | count | [m7-after-load.txt](docs/measurements/m7-after-load.txt) | `load file=` | `friendships` |
| warm findUser median, before | 1291 | nanoseconds | [m7-before-warm-lookup.txt](docs/measurements/m7-before-warm-lookup.txt) | `warm engine=graphstore kind=findUser ` | `median_ns` |
| warm findUser nearest-rank tail, before | 6500 | nanoseconds | [m7-before-warm-lookup.txt](docs/measurements/m7-before-warm-lookup.txt) | `warm engine=graphstore kind=findUser ` | `p99_ns` |
| warm friendsOf median, before | 1333 | nanoseconds | [m7-before-warm-lookup.txt](docs/measurements/m7-before-warm-lookup.txt) | `warm engine=graphstore kind=friendsOf ` | `median_ns` |
| warm friendsOf nearest-rank tail, before | 2833 | nanoseconds | [m7-before-warm-lookup.txt](docs/measurements/m7-before-warm-lookup.txt) | `warm engine=graphstore kind=friendsOf ` | `p99_ns` |
| warm isFriend median, before | 1667 | nanoseconds | [m7-before-warm-lookup.txt](docs/measurements/m7-before-warm-lookup.txt) | `warm engine=graphstore kind=isFriend ` | `median_ns` |
| warm isFriend nearest-rank tail, before | 2334 | nanoseconds | [m7-before-warm-lookup.txt](docs/measurements/m7-before-warm-lookup.txt) | `warm engine=graphstore kind=isFriend ` | `p99_ns` |
| warm findUser median, after | 708 | nanoseconds | [m7-after-warm-lookup.txt](docs/measurements/m7-after-warm-lookup.txt) | `warm engine=graphstore kind=findUser ` | `median_ns` |
| warm findUser nearest-rank tail, after | 1209 | nanoseconds | [m7-after-warm-lookup.txt](docs/measurements/m7-after-warm-lookup.txt) | `warm engine=graphstore kind=findUser ` | `p99_ns` |
| warm friendsOf median, after | 792 | nanoseconds | [m7-after-warm-lookup.txt](docs/measurements/m7-after-warm-lookup.txt) | `warm engine=graphstore kind=friendsOf ` | `median_ns` |
| warm friendsOf nearest-rank tail, after | 1208 | nanoseconds | [m7-after-warm-lookup.txt](docs/measurements/m7-after-warm-lookup.txt) | `warm engine=graphstore kind=friendsOf ` | `p99_ns` |
| warm isFriend median, after | 667 | nanoseconds | [m7-after-warm-lookup.txt](docs/measurements/m7-after-warm-lookup.txt) | `warm engine=graphstore kind=isFriend ` | `median_ns` |
| warm isFriend nearest-rank tail, after | 1000 | nanoseconds | [m7-after-warm-lookup.txt](docs/measurements/m7-after-warm-lookup.txt) | `warm engine=graphstore kind=isFriend ` | `p99_ns` |
| warm findUser median, unordered_map baseline | 250 | nanoseconds | [m7-baseline-map.txt](docs/measurements/m7-baseline-map.txt) | `warm engine=map kind=findUser ` | `median_ns` |
| warm friendsOf median, unordered_map baseline | 333 | nanoseconds | [m7-baseline-map.txt](docs/measurements/m7-baseline-map.txt) | `warm engine=map kind=friendsOf ` | `median_ns` |
| warm isFriend median, unordered_map baseline | 125 | nanoseconds | [m7-baseline-map.txt](docs/measurements/m7-baseline-map.txt) | `warm engine=map kind=isFriend ` | `median_ns` |
| warm findUser median, SQLite baseline | 3375 | nanoseconds | [m7-baseline-sqlite.txt](docs/measurements/m7-baseline-sqlite.txt) | `warm engine=sqlite kind=findUser ` | `median_ns` |
| warm friendsOf median, SQLite baseline | 2875 | nanoseconds | [m7-baseline-sqlite.txt](docs/measurements/m7-baseline-sqlite.txt) | `warm engine=sqlite kind=friendsOf ` | `median_ns` |
| warm isFriend median, SQLite baseline | 2500 | nanoseconds | [m7-baseline-sqlite.txt](docs/measurements/m7-baseline-sqlite.txt) | `warm engine=sqlite kind=isFriend ` | `median_ns` |
| cold findUser median with index, after | 152208 | nanoseconds | [m7-after-lookup-time.txt](docs/measurements/m7-after-lookup-time.txt) | `lookup kind=findUser path=index ` | `median_ns` |
| cold friendsOf median with index, after | 169958 | nanoseconds | [m7-after-lookup-time.txt](docs/measurements/m7-after-lookup-time.txt) | `lookup kind=friendsOf path=index ` | `median_ns` |
| cold isFriend median with index, after | 170792 | nanoseconds | [m7-after-lookup-time.txt](docs/measurements/m7-after-lookup-time.txt) | `lookup kind=isFriend path=index ` | `median_ns` |
| read speed with 1 thread, after | 16271 | lookups per second | [m7-after-read-threads.txt](docs/measurements/m7-after-read-threads.txt) | `read threads=1 ` | `lookups_per_sec` |
| read speed with 2 threads, after | 173251 | lookups per second | [m7-after-read-threads.txt](docs/measurements/m7-after-read-threads.txt) | `read threads=2 ` | `lookups_per_sec` |
| read speed with 4 threads, after | 131244 | lookups per second | [m7-after-read-threads.txt](docs/measurements/m7-after-read-threads.txt) | `read threads=4 ` | `lookups_per_sec` |
| read speed with 8 threads, after | 178646 | lookups per second | [m7-after-read-threads.txt](docs/measurements/m7-after-read-threads.txt) | `read threads=8 ` | `lookups_per_sec` |
| store-clean open median, before | 3420082 | microseconds | [m7-before-open-time.txt](docs/measurements/m7-before-open-time.txt) | `open kind=store-clean summary ` | `median_us` |
| network-clean open median, before | 4914179 | microseconds | [m7-before-open-time.txt](docs/measurements/m7-before-open-time.txt) | `open kind=network-clean summary ` | `median_us` |
| store-wal open median, before | 5292921 | microseconds | [m7-before-open-time.txt](docs/measurements/m7-before-open-time.txt) | `open kind=store-wal summary ` | `median_us` |
| network-wal open median, before | 6752181 | microseconds | [m7-before-open-time.txt](docs/measurements/m7-before-open-time.txt) | `open kind=network-wal summary ` | `median_us` |
| store-clean open median, after | 1914627 | microseconds | [m7-after-open-time.txt](docs/measurements/m7-after-open-time.txt) | `open kind=store-clean summary ` | `median_us` |
| network-clean open median, after | 2086547 | microseconds | [m7-after-open-time.txt](docs/measurements/m7-after-open-time.txt) | `open kind=network-clean summary ` | `median_us` |
| store-wal open median, after | 2845977 | microseconds | [m7-after-open-time.txt](docs/measurements/m7-after-open-time.txt) | `open kind=store-wal summary ` | `median_us` |
| network-wal open median, after | 3199992 | microseconds | [m7-after-open-time.txt](docs/measurements/m7-after-open-time.txt) | `open kind=network-wal summary ` | `median_us` |
| loaded-store recovery reopen, before | 6391837 | microseconds | [m7-before-recovery-large.txt](docs/measurements/m7-before-recovery-large.txt) | `open open_us=` | `open_us` |
| loaded-store recovery reopen, after | 2632057 | microseconds | [m7-after-recovery-large.txt](docs/measurements/m7-after-recovery-large.txt) | `open open_us=` | `open_us` |
| CRC throughput, before | 431784032 | bytes per second | [m7-before-open-time.txt](docs/measurements/m7-before-open-time.txt) | `crc32 bytes=` | `bytes_per_sec` |
| CRC throughput, after | 1663265040 | bytes per second | [m7-after-open-time.txt](docs/measurements/m7-after-open-time.txt) | `crc32 bytes=` | `bytes_per_sec` |
| graphstore load | 8882523 | microseconds | [m7-after-warm-lookup.txt](docs/measurements/m7-after-warm-lookup.txt) | `load load_us=` | `load_us` |
| unordered_map baseline load | 295374 | microseconds | [m7-baseline-map.txt](docs/measurements/m7-baseline-map.txt) | `load engine=map ` | `load_us` |
| SQLite baseline load | 6800393 | microseconds | [m7-baseline-sqlite.txt](docs/measurements/m7-baseline-sqlite.txt) | `load engine=sqlite ` | `load_us` |
| SQLite baseline reopen | 1612 | microseconds | [m7-baseline-sqlite.txt](docs/measurements/m7-baseline-sqlite.txt) | `open engine=sqlite ` | `open_us` |

<!-- END generated by tools/docs/readme_numbers.sh -->

The `graphstore load` row above is the `DurableStore::replaceAll` time inside
`graphstore_warm_lookup`, measured the same way as the two baseline loads below it; the
`graphstore load` command's own timing is in `docs/measurements/m7-after-load.txt`.

One run of `tools/bench/bench_suite.sh` measured:

- users and friendships loaded from a generated users file with `graphstore load`, and the time to
  read the file and write the store:
  [docs/measurements/m6-load.txt](docs/measurements/m6-load.txt)
- lookup time with and without the index for `findUser`, `friendsOf` and `isFriend`:
  [docs/measurements/m6-lookup-time.txt](docs/measurements/m6-lookup-time.txt)
- read speed with 1, 2, 4 and 8 threads on one store:
  [docs/measurements/m6-read-threads.txt](docs/measurements/m6-read-threads.txt)
- recovery time after `kill -9` on the crash harness store:
  [docs/measurements/m6-recovery-time.txt](docs/measurements/m6-recovery-time.txt)
- recovery time after `kill -9` of a `graphstore shell` on the loaded store:
  [docs/measurements/m6-recovery-large.txt](docs/measurements/m6-recovery-large.txt)
- graph query time on the loaded store for shortest path and groups:
  [docs/measurements/m6-graph-large.txt](docs/measurements/m6-graph-large.txt)
- graph query time on a smaller store for all four kinds, suggestions and distance included:
  [docs/measurements/m6-graph-small.txt](docs/measurements/m6-graph-small.txt)
- the suite's own arguments and the exit code of each step:
  [docs/measurements/m6-suite.txt](docs/measurements/m6-suite.txt)

The milestone 7 run of `tools/bench/m7_suite.sh` before the fixes, one raw file per step:

- users and friendships loaded with `graphstore load`: [docs/measurements/m7-before-load.txt](docs/measurements/m7-before-load.txt)
- cold lookup time with and without the index: [docs/measurements/m7-before-lookup-time.txt](docs/measurements/m7-before-lookup-time.txt)
- read speed with 1, 2, 4 and 8 threads: [docs/measurements/m7-before-read-threads.txt](docs/measurements/m7-before-read-threads.txt)
- recovery time after `kill -9` on the crash harness store: [docs/measurements/m7-before-recovery-time.txt](docs/measurements/m7-before-recovery-time.txt)
- recovery time after `kill -9` of a `graphstore shell` on the loaded store: [docs/measurements/m7-before-recovery-large.txt](docs/measurements/m7-before-recovery-large.txt)
- graph query time on the loaded store: [docs/measurements/m7-before-graph-large.txt](docs/measurements/m7-before-graph-large.txt)
- graph query time on the smaller store: [docs/measurements/m7-before-graph-small.txt](docs/measurements/m7-before-graph-small.txt)
- warm lookup time with every page in the pools: [docs/measurements/m7-before-warm-lookup.txt](docs/measurements/m7-before-warm-lookup.txt)
- open time, clean and with a log to replay, and CRC32 throughput: [docs/measurements/m7-before-open-time.txt](docs/measurements/m7-before-open-time.txt)
- the suite's own arguments and the exit code of each step: [docs/measurements/m7-before-suite.txt](docs/measurements/m7-before-suite.txt)

The milestone 7 run of `tools/bench/m7_suite.sh` after the fixes, one raw file per step:

- users and friendships loaded with `graphstore load`: [docs/measurements/m7-after-load.txt](docs/measurements/m7-after-load.txt)
- cold lookup time with and without the index: [docs/measurements/m7-after-lookup-time.txt](docs/measurements/m7-after-lookup-time.txt)
- read speed with 1, 2, 4 and 8 threads: [docs/measurements/m7-after-read-threads.txt](docs/measurements/m7-after-read-threads.txt)
- recovery time after `kill -9` on the crash harness store: [docs/measurements/m7-after-recovery-time.txt](docs/measurements/m7-after-recovery-time.txt)
- recovery time after `kill -9` of a `graphstore shell` on the loaded store: [docs/measurements/m7-after-recovery-large.txt](docs/measurements/m7-after-recovery-large.txt)
- graph query time on the loaded store: [docs/measurements/m7-after-graph-large.txt](docs/measurements/m7-after-graph-large.txt)
- graph query time on the smaller store: [docs/measurements/m7-after-graph-small.txt](docs/measurements/m7-after-graph-small.txt)
- warm lookup time with every page in the pools: [docs/measurements/m7-after-warm-lookup.txt](docs/measurements/m7-after-warm-lookup.txt)
- open time, clean and with a log to replay, and CRC32 throughput: [docs/measurements/m7-after-open-time.txt](docs/measurements/m7-after-open-time.txt)
- the suite's own arguments and the exit code of each step: [docs/measurements/m7-after-suite.txt](docs/measurements/m7-after-suite.txt)

The milestone 7 baselines from `tools/baseline/baseline_time.sh`:

- warm lookups on a `std::unordered_map`: [docs/measurements/m7-baseline-map.txt](docs/measurements/m7-baseline-map.txt)
- load, reopen and warm lookups on SQLite: [docs/measurements/m7-baseline-sqlite.txt](docs/measurements/m7-baseline-sqlite.txt)

The benchmark suite sections of [docs/measurements.md](docs/measurements.md) list the step that
writes each raw file. Part 6 of the study guide explains how to read the results.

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
6. Benchmarks and a command-line tool (done): `graphstore` loads data, adds users and friendships
   and runs shortest path, groups, suggestions and stats in an interactive shell, which is the
   demo; explained in [part 6 of the study guide](docs/study-guide/06-cli-benchmarks.md).
7. Performance pass (done): warm index lookups search tree nodes in place in the buffer pool,
   whose least-recently-used list allocates nothing, and open checks CRC32 eight bytes at a time,
   checks each logged image once and reads each data page once; measured before and after at ten
   times the milestone 6 size, beside a `std::unordered_map` and a SQLite baseline, in
   [docs/measurements.md](docs/measurements.md).
8. TCP server (done): `graphstore_server` serves a store over its own length-prefixed protocol,
   one thread per client under a cap, with `graphstore_client` and a load generator; load runs
   and a `kill -9` loop over the network are in [docs/measurements.md](docs/measurements.md),
   explained in [part 7 of the study guide](docs/study-guide/07-server.md).
9. Hardening (done): every open except `load` refuses to create a store, so a store removed after
   its existence check is reported missing and never recreated empty, and the server closes a
   connection that stays idle past its idle timeout and frees the slot. The runs of the real
   programs on a missing path, in [docs/measurements-m9-m12.md](docs/measurements-m9-m12.md),
   show the existence check those programs make before they open a store; the store's own check
   under its lock, for a store removed after that check, is covered by the tests in
   `tests/m9_followup/`.
10. Multi-step transactions (done): `begin`, `commit` and `rollback` in the library, `graphstore
    shell` and every server connection; a commit is one group of log records that survives a
    `kill -9` whole or not at all, checked by a `kill -9` loop in
    [docs/measurements-m9-m12.md](docs/measurements-m9-m12.md) and explained in
    [part 8 of the study guide](docs/study-guide/08-transactions.md).
11. Leader-follower replication (done): `graphstore_server --leader` ships its closed log groups
    over its own protocol to read-only followers started with `--follow-host` and
    `--follow-port`, which catch up after a restart and fall back to a snapshot of the data file;
    `kill -9` loops of the leader and of the follower are in
    [docs/measurements-m9-m12.md](docs/measurements-m9-m12.md), explained in
    [part 9 of the study guide](docs/study-guide/09-replication.md).
12. Authentication and TLS (done): `--token-file` makes every client, a follower included, send a
    pre-shared token first, compared in constant time and refused over plaintext unless
    `--allow-plaintext-auth` is given, and an opt-in `-DGRAPHSTORE_TLS=ON` build serves TLS with
    `--tls-cert` and `--tls-key`; the checks on the real programs are in
    [docs/measurements-m9-m12.md](docs/measurements-m9-m12.md).

## Limits

- no GUI: the Qt app was dropped and is kept in git history; the demo is the `graphstore` CLI
  shell
- no networking beyond `graphstore_server`: one TCP listener with its own protocol; TLS only in
  the opt-in `-DGRAPHSTORE_TLS=ON` build, no authentication unless a token file is given, and no
  remote load
- the server closes a connection that sends no bytes for its idle timeout (`--idle-timeout`,
  default in `tools/server/README.md`), so a client that waits longer between requests must
  reconnect; before auth the whole handshake, greeting and auth line must finish within one
  idle timeout from accept, and a response the client stops reading is dropped after one
  idle timeout with no progress
- the server and its clients take IPv4 addresses written as numbers only; names are not resolved
- stopping the server waits for a client that has stopped reading a large response, because a
  send in progress is never interrupted; an operator who cannot wait sends SIGKILL, which loses
  no acknowledged change
- no query language: the shell takes fixed commands with arguments, and the library takes C++ calls
- no replication beyond one leader with read-only followers: no replication between leaders and
  no failover
- a follower rebuilds its in-memory graph and its index after every applied batch, and a snapshot
  holds the whole data file in the leader's memory while it is sent; a leader sends one snapshot
  at a time and a stream holds it for its whole transfer, however slowly its follower reads, so
  other followers that need one keep resubscribing, in no set order, until it ends, and any
  client that can reach a leader can start such a stream
- a follower whose store fails after an apply or install began to change it stops replicating
  until it is restarted, and answers every read and `checkpoint` with the store error; writes,
  `load` and `repl-follow` keep their usual refusals. A batch or snapshot refused while the store
  is still untouched leaves it replicating
- no multi-step transactions commit side by side: each commit runs alone and fails with
  `Conflict` when another change committed after its `begin`
- suggestions (`suggest`) and distance (`distance`) run one breadth-first search per user, so their
  time grows with users times friendships; the measurements time them on a smaller store
- `load` overwrites the whole store; there is no merge of a users file into a store
- only `load` creates a store. Every other command on a store path that does not exist fails with
  `<store>: no store at this path; only load creates a store` and creates no file, and a `load`
  refused on such a path for its arguments or its users file creates no file there either, since
  it reads the file before it opens the store. `graphstore shell` on a missing path fails the same
  way, and every command, `load` included, refuses a store whose data file is gone while its log
  or index remains
- a store error during `load` on a new path after the store files were created (a failed write)
  leaves that empty store
- the store existence check runs before `DurableNetwork::open`, and only `load` opens with
  create, so a store removed between the two is reported missing with the same no-store line and
  never recreated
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
- a reader that finds every buffer pool frame pinned gets `PoolFull` at once; it does not wait
- `DurableNetwork::network()` is for single-threaded use only; other threads must use the query
  methods
- the ThreadSanitizer suite runs in CI on Linux only; on macOS run it locally with
  `tools/ci/tsan_suite.sh <build-dir>`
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
- the measurements are single runs on one shared Mac, not averages over repeated runs
- `displayPosts` accepts a `showOnlyPublic` flag but ignores it, so private posts are listed too
- posts are not stored durably: the store, `DurableNetwork` and the `graphstore` CLI keep only
  users and friendships, and a post added with `addPost` is gone after a restart

## More

- [Study guide, part 1: modern base](docs/study-guide/01-modern-base.md)
- [Study guide, part 2: storage engine](docs/study-guide/02-storage-engine.md)
- [Study guide, part 3: write-ahead log and crash recovery](docs/study-guide/03-wal-recovery.md)
- [Study guide, part 4: B+ tree index](docs/study-guide/04-btree-index.md)
- [Study guide, part 5: concurrency](docs/study-guide/05-concurrency.md)
- [Study guide, part 6: command-line tool and benchmarks](docs/study-guide/06-cli-benchmarks.md)
- [Study guide, part 7: TCP server and wire protocol](docs/study-guide/07-server.md)
- [Study guide, part 8: transactions](docs/study-guide/08-transactions.md)
- [Study guide, part 9: replication](docs/study-guide/09-replication.md)
- [Measurements](docs/measurements.md)
- [Measurements: hardening, transactions, replication and security](docs/measurements-m9-m12.md)
- [Server, protocol, replication and TLS notes](tools/server/README.md)
- [Storage engine notes](src/storage/README.md)
- [Security policy](SECURITY.md)
