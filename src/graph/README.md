# src/graph

In-memory graph model, built as `graphstore_graph`. `Network` owns the users, each
`User` owns its posts and holds an adjacency list of friend ids.

## Invariants

- A user id equals its position in `Network::users_`. Traversals index by id, so
  `addUser` rejects (returns -1) a null user or one whose id is not `numUsers()`, and
  `readUsers` stops at such a record and drops friend ids that name no user. A friend
  id may still name no user (`User::addFriend` takes any id), so queries skip friend
  ids `>= numUsers()`.
- `Network` and `User` are move-only: they own through `std::unique_ptr`, so a copy
  would mean a deep copy.
- `getUser` and `displayPosts` return non-owning pointers, valid while the `Network`
  lives and is not reloaded.
- `getLaughs`, `getLoves` and `getHates` equal the sizes of the reactor id lists, and
  every generated reactor id names an existing user.
- Only C++ standard, OS and project headers. `tools/ci/check_std_only.sh` enforces this
  in CI.
- GoogleTest links only into test targets; `graphstore_graph` never links it.

## Decisions

- Single ownership uses `unique_ptr`, not `shared_ptr`: nothing shares a user or a post.
- Load problems go to a `std::ostream&` and the return stays `int` (0 ok, -1 any
  problem); every -1 writes one diag line per problem and a 0 writes none. Loading
  never aborts the process. Callers keep the `int` contract, and richer error types can
  come with the storage engine.
- `showOnlyPublic` is accepted and ignored. This is a known limit that tests pin.
- Posts are loaded from a file but never written back; `addPost` changes memory only.
- These classes stay in the global namespace; engine code outside this directory uses
  namespace `graphstore`. Moving them into a namespace would touch every line of these files
  and every test call, and would muddy `git log --follow` and blame.
- `getUser` and `displayPosts` return raw observer pointers, not references or ids, so
  existing call sites stay unchanged; the cost is a pointer that dangles once the `Network`
  is destroyed or reloaded.
- Reactions come from one `Network`-owned `std::mt19937`, seeded from `std::random_device`
  (`setRandomSeed` makes them reproducible). A per-post clock seed repeats values within one
  second. Each kind gets at most min(20, `numUsers()`) distinct existing user ids.
