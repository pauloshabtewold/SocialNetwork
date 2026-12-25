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
src/storage/          page store library graphstore_storage: pages, buffer pool, records
src/db/               library graphstore_db: saves and loads a Network through the page store
tests/                GoogleTest suites, test data, sanitizer canaries, include and docs checks
tests/storage/        GoogleTest suites for the page store (graphstore_storage_tests)
tools/ci/             check_std_only.sh, which fails on includes outside the standard library
                      and its POSIX allow-list
.github/              GitHub Actions workflow: ASan and UBSan job, gcc Release job
docs/study-guide/     study guide, one file per part
```

Removed and kept in git history: the Qt app (main.cpp, socialnetworkwindow.h, socialnetworkwindow.cpp, socialnetwork.ui), network.pro, network_en_US.ts and the old console program social_network.cpp.

## Persistence

Only users and friendships are written to disk today, by two paths:

- Text: `Network::writeUsers` saves them to a plain text file and `Network::readUsers` loads
  them back with every field intact.
- Page store: `graphstore::saveUsersToStore` and `graphstore::loadUsersFromStore` in `src/db`
  save and load them as checksummed pages ([src/storage/README.md](src/storage/README.md)).

Posts stay on the text path and are not saved: `readPosts`
loads a posts file, but `addPost` changes memory only and there is no `writePosts`, so a post
created with `addPost` during a session is gone after a restart.

## Roadmap

Each milestone is built, tested in CI and merged to `main` before the next one starts.

1. Modern base (done): C++20, CMake, `std::unique_ptr` ownership, GoogleTest tests for the graph
   behavior, GitHub Actions with AddressSanitizer and UndefinedBehaviorSanitizer.
2. Storage engine (done): a library with no Qt and no third-party code, fixed-size pages on disk with
   checksums, and a memory cache with a size limit.
3. Write-ahead log and crash recovery: a change that was confirmed is never lost.
4. B+ tree index on disk for looking up users and friendships.
5. Concurrency: safe use from several threads at once, tested with ThreadSanitizer.
6. Benchmarks and a command-line tool with an interactive shell to load data, add users and
   friendships, and run shortest path, groups, suggestions and stats. This shell is the demo.

No performance numbers are published yet because none have been measured. Numbers will appear
here only from saved benchmark runs, next to the machine and the command that produced them.

## Limits

- no GUI (the original Qt app is kept in git history)
- no networking: GraphStore is an in-process C++ library, not a server
- no query language: queries are C++ function calls
- no replication
- no multi-step transactions
- a store save is not crash-safe: a save that is interrupted, or fails after opening the file,
  loses the previous store file until milestone 3
- the page store has no record update or delete
- `displayPosts` accepts a `showOnlyPublic` flag but ignores it, so private posts are listed too

## More

- [Study guide, part 1: modern base](docs/study-guide/01-modern-base.md)
- [Study guide, part 2: storage engine](docs/study-guide/02-storage-engine.md)
- [Storage engine notes](src/storage/README.md)
- [Security policy](SECURITY.md)
