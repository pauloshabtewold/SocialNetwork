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

## Decisions

- Single ownership uses `unique_ptr`, not `shared_ptr`: nothing shares a user or a post.
- Load problems go to a `std::ostream&` and the return stays `int` (0 ok, -1 any
  problem); every -1 writes one diag line per problem and a 0 writes none. Loading
  never aborts the process.
- `showOnlyPublic` is accepted and ignored. This is a known limit that tests pin.
- Posts are loaded from a file but never written back; `addPost` changes memory only.
- These classes stay in the global namespace; engine code outside this directory uses
  namespace `graphstore`.
