# SocialNetwork

A social graph engine in C++ with a Qt desktop front end. Users, friendships and posts are
held in an in-memory graph; the interesting part is `Network`, which answers reachability,
distance, community and recommendation queries over it.

## Build and run

Requires Qt and a C++ compiler. From a clean clone:

```bash
qmake network.pro
make
./network            # or: open network.pro in Qt Creator and press Run
```

## The graph engine

`network.h` / `network.cpp` own the graph. Users are stored in a `users_` vector and each
`User` carries its own adjacency list, so a user id is an index and traversal is a walk over
neighbour ids.

**`shortestPath(from, to)` — breadth-first search.** A queue plus a `visited` vector, with a
`prev` predecessor array recorded as the frontier expands. On reaching the target it walks
`prev` backwards to `from` and reverses, so the return value is the path itself rather than
just its length. BFS rather than DFS because the graph is unweighted, where the first time a
node is reached is already the shortest way to reach it.

**`dfs(id, visited)` — iterative depth-first traversal.** An explicit `std::stack` rather than
recursion, so depth is bounded by heap rather than by the call stack. Marks on push instead of
on pop, which keeps a node from being queued twice by two different neighbours. Returns every
node reachable from the start — that is, one connected component.

**`groups()` — connected components.** Sweeps every id, and each time it finds an unvisited one
runs `dfs` from there and collects the component. The shared `visited` vector across calls is
what makes the whole sweep linear in nodes and edges rather than quadratic.

**`distanceUser(from, to, distance)` — degree of separation.** Finds a user exactly `distance`
hops away by running `shortestPath` to each candidate and testing the path length. Sets `to` to
`-1` when nobody sits at that distance.

**`suggestFriends(who, score)` — friend recommendation.** Considers only users at distance
exactly 2 — friends of friends, never someone already a friend — and scores each by how many
connections they share with `who`. The highest scorer wins, with `score` returned by reference
so the caller can show the strength of the suggestion, not just the name.

## Layout

```
network.{h,cpp}               graph engine: BFS, DFS, components, recommendation, file I/O
user.{h,cpp}                  user model and its adjacency list
post.{h,cpp}                  posts
incomingPost.{h,cpp}          incoming post feed
socialnetworkwindow.{h,cpp}   Qt main window
socialnetwork.ui              Qt Designer layout
network.pro                   qmake project file
```

`readUsers` / `writeUsers` and `readPosts` / `addPost` persist the graph and the feed to disk,
so a session survives a restart.
