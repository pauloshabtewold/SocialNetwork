# GraphStore study guide, part 4: B+ tree index

This guide covers milestone 4: the B+ tree in `src/storage/btree.h`, the index file in
`src/storage/index_file.h`, the changes to `DurableStore` (lookups in
`src/storage/durable_store_lookup.cpp`, the index check in `src/storage/index_verify.h`) and the
lookup program in `tools/lookup`. Each part says how the code works, why it was built that way, what else was
considered, likely interview questions with answers, and exercises to code yourself. Read
[part 3](03-wal-recovery.md) first, and run the quickstart in the README so a configured `build`
directory exists. Tests you write go in files of your own under `tests/storage`. Measured lookup
times are in [measurements.md](../measurements.md).

## Part 1: Node format, search and range scans

### How it works here

Every node is one 4096-byte page. After the 32-byte page header come an entry count, the tree kind,
the level (0 for a leaf) and one 8-byte link. In a leaf the link names the next leaf; in an internal
node it names the leftmost child. Entries start at byte 48, have a fixed width and are sorted.

A key is an `IndexKey`, a pair compared first by `hi` and then by `lo`. The users tree uses
(user id, 0) and stores the record's page and slot as the value. The friendships tree uses
(user id, friend id) and stores no value. A leaf therefore holds 224 users entries or 253
friendships entries, and an internal node holds 253 users separators or 168 friendships separators.

A search starts at the root, binary searches the separators for the rightmost one that is not above
the key, follows that child and repeats down to a leaf. `scanFrom` finds the first key at or above
its argument and then walks the next-leaf links until the callback returns false. `friendsOf(id)`
scans from (id, 0) and stops at the first key with another `hi`.

`BTree` never touches a file. It asks a `NodeAccess` to read, modify or create a page. Tests use a
map in memory, a mutation uses its scratch copies, lookups use the index buffer pool and a bulk
build writes through a pool of the new file.

### Why this way

A wide node keeps the tree shallow, so a lookup reads few pages. Fixed-width entries make a node
binary searchable with no slot directory. Keeping all entries in the leaves and linking them turns
a range into one descent and a walk. Ordering friendships by user first puts one user's friends
next to each other. The `NodeAccess` seam lets one implementation of the tree serve tests, logged
mutations and lookups.

### Alternatives considered

- A hash index. It answers exact lookups, but a user's friends would be scattered, so `friendsOf`
  would need a second structure.
- A friendships tree whose values are record locations. Rejected: friendship records move, and each
  move would change a leaf that then has to be logged.
- Clustering the friendships inside the tree and dropping the record pages. Rejected: the data file
  format would change and the earlier loader could not read it.
- Variable-length entries with a slot directory, as record pages have. Not needed for integer keys.

### Interview questions

1. **Why a B+ tree and not a binary search tree?**
   The unit of I/O is a page. A node holding a few hundred keys needs far fewer page reads per
   lookup than a node holding one.
2. **What is a covering index, and where is one here?**
   An index that answers a query without reading the records. `friendsOf` and `isFriend` are
   answered from the friendships tree alone.
3. **What does a separator mean?**
   It is the first key of the subtree on its right, fixed at split time. A key equal to it goes
   right.
4. **Why must `scanFrom` remember the leaves it visited?**
   Emptied leaves stay linked. A damaged link that formed a cycle of empty leaves would never yield
   a key that stops the scan, so a repeat is reported as `Corruption`.
5. **What protects a lookup from a damaged page?**
   The page CRC32 and header id are checked on read, then the node's type, kind, level and entry
   count, before any entry is read.

### Exercises

1. **Goal:** write your own `NodeAccess` over a `std::map`, then insert 225 user keys in ascending
   order into one tree and in descending order into another. Predict how many entries each leaf
   holds before you assert it.
   **Files:** a test file of your own in `tests/storage`, suite `BTree`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R BTree --output-on-failure`
   Done when your prediction is asserted and every `BTree` test passes.
2. **Goal:** give one user enough friends to span two leaves, collect them with `scanFrom` and check
   that they come out ascending and that no other user's keys appear.
   **Files:** a test file of your own in `tests/storage`, suite `BTree`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R BTree --output-on-failure`
   Done when every `BTree` test passes.
3. **Goal:** swap two keys inside a leaf page of your map and assert that `verify` returns
   `Corruption` naming that page.
   **Files:** a test file of your own in `tests/storage`, suite `BTree`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R BTree --output-on-failure`
   Done when every `BTree` test passes.

## Part 2: Splits, deletes and the image bound

### How it works here

An insert first descends without changing anything, noting which nodes on the path are full. A
duplicate key, or a full path in a tree already at its height cap, is refused at this point. Then
the key goes into its leaf. A leaf over capacity splits: half stays, half moves to a new right
sibling, and the sibling's first key is pushed into the parent. An internal node splits the same
way, except that its middle separator moves up and leaves no copy below. A split of the root adds a
level.

There is one exception to the half split. When the full node is the rightmost of its level and the
incoming key is above all its keys, the old node stays full. A leaf's sibling then takes only that
key. An internal node moves that key up, and its sibling holds no separator, only the new child.

`erase` removes a key from its leaf and does nothing else.

One log record holds at most `kMaxDataImages` = 8 data pages and `kMaxIndexImages` = 16 index
pages. With `kMaxIndexHeight` = 4, one insert changes at most 7 index pages, so the two inserts of
a new friendship plus the index meta page need at most 15. `DurableStore` refuses `addUser` or
`addFriendship` before touching a page when a tree is at the cap and its root has too little room.
`replaceAll` bulk builds its trees, so it works out the height the build would have
(`bulkBuildHeight`) and returns `InvalidArgument` before any write when that is above the cap.

### Why this way

User ids only grow, so every users insert lands at the right edge. Half splits there would leave
every finished leaf half empty for good. A mutation must be one record so it is all-or-nothing, a
record holds a bounded number of pages, and the height cap is what bounds the pages. Refusing early
matters because a failure in the middle of a mutation poisons the store. Not merging keeps a
removal to one leaf per tree key plus the meta page. The limits are design defaults, not measured
optima.

### Alternatives considered

- Merging or borrowing on delete. Rejected: more cases to log and recover, to save space
  only after heavy removal.
- An unbounded record split over several log records. Rejected: it needs commit records.
- Splitting full nodes on the way down. Rejected: it splits before knowing that the insert is new.
- Always splitting in half. Simpler, and wasteful for ids that arrive in order.

### Interview questions

1. **How many pages can one insert change?**
   With h the height after the insert, at most 2h - 1 tree pages. If the root does not split, the
   h - 1 levels below it can each split and the root changes: 2(h - 1) + 1. If the root splits, the
   tree had height h - 1, so that is h - 1 splits and one new root, again 2h - 1 pages.
2. **What does never merging cost, and what does it not cost?**
   Space: emptied leaves stay in the file. Correctness is unaffected, because separators still route
   each key to one leaf.
3. **Why does an internal split move a key up while a leaf split copies it?**
   Leaves hold the data, so every key must stay in a leaf. A separator only routes.
4. **Why refuse a full index before the mutation starts?**
   Data pages would already be changed in scratch, and any failure inside a mutation poisons the
   handle. An early refusal leaves the store usable.
5. **Why does the height cap not limit this project in practice?**
   Each level multiplies the capacity by the node fan-out, which is in the hundreds, so the cap is
   reached only after many millions of keys.

### Exercises

1. **Goal:** record which pages your `NodeAccess` modifies or creates during each insert and assert
   that the count never exceeds 2h - 1, with h the height after the insert.
   **Files:** a test file of your own in `tests/storage`, suite `BTree`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R BTree --output-on-failure`
   Done when every `BTree` test passes.
2. **Goal:** erase every key of a middle leaf, then show that `find`, `scanFrom` and `verify` still
   succeed and that no page was freed.
   **Files:** a test file of your own in `tests/storage`, suite `BTree`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R BTree --output-on-failure`
   Done when every `BTree` test passes.
3. **Goal:** open a store with `indexMaxHeight` set to 1 and add users until one is refused. Predict
   which call fails, and show that `addFriendship` still works afterwards.
   **Files:** a test file of your own in `tests/storage`, suite `IndexStore`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R IndexStore --output-on-failure`
   Done when every `IndexStore` test passes.

## Part 3: The index file, the log and rebuilds

### How it works here

The index lives in `<store>.idx`. Page 0 is the index meta: a magic, a version, the two roots with
their heights and entry counts, and the binding fields. Index page ids have bit 63 set
(`kIndexPageFlag`). That bit is in the page header and in the log image, so one record holds pages
of both files and `recoverStore` sends each image to the right one.

The binding is three things about the records: the LSN of data page 0, the user and friendship
record counts, and a record digest. The digest is a wrapping sum of one 64-bit hash per user record
(id and location) and one per directed friendship. A mutation adds or subtracts its own terms. At
open the store reads every record, computes the same values and compares. On any difference, or a
missing file, it rebuilds: sorted keys are bulk loaded into `<store>.idx.tmp`, which is synced and
renamed over the index.

The log position alone is not enough. A snapshot leaves every data page LSN at 0. If an older
binary, which keeps no index, writes another snapshot with the same counts, position and counts both
still match and only the digest differs.

`saveUsers` and `replaceAll` remove the index, and sync the directory, before the new data file is
renamed in.

A checksum failure, a wrong magic or an unknown version is an error naming the file. It is never
rebuilt over.

### Why this way

The index can always be recomputed from the records, so the records are the authority. A separate
file leaves the data file in its earlier format. Sharing the log makes data and index change
together with no second commit protocol. A sum is independent of order and cheap to update inside a
mutation. Rebuilding over damage would hide a failing disk.

### Alternatives considered

- Index pages inside the data file. Rejected: user pages must precede friendship pages and the
  loader rejects other page types, so the format version would change.
- A second log for the index. Rejected: two logs would need to agree after a crash.
- Rebuilding the index at every open and never logging it. Rejected: it is not an on-disk index.
- A version counter in the data meta page. Rejected: an older binary would not maintain it.

### Interview questions

1. **How do data and index stay consistent after a crash?**
   Both kinds of page are in one record with one CRC32, so redo applies all of a change or none.
2. **What happens to a store written before milestone 4?**
   It has no index file. Open builds one from the records; the data is unchanged.
3. **Can the digest accept a wrong index?**
   Only if another set of records gives the same sum, position and counts. `verifyIndex` compares
   key by key and would find it.
4. **Why remove the index before renaming a new data file in?**
   So no crash leaves a new data file beside an index of the old records. A missing index is
   harmless.
5. **Why did the WAL format version stay the same?**
   A flagged id is a new value in the existing 64-bit id field. The layout of a record is unchanged.

### Exercises

1. **Goal:** delete `<store>.idx` of a closed store, reopen it and check `lastRecovery().indexRebuilt`
   on this open and on the next.
   **Files:** a test file of your own in `tests/storage`, suite `IndexLifecycle`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R IndexLifecycle --output-on-failure`
   Done when every `IndexLifecycle` test passes.
2. **Goal:** close a store and copy its index, reopen, make changes, close, put the old copy back
   and reopen. Say in a comment which binding fields differ, then assert the rebuild.
   **Files:** a test file of your own in `tests/storage`, suite `IndexLifecycle`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R IndexLifecycle --output-on-failure`
   Done when every `IndexLifecycle` test passes.
3. **Goal:** crash an `addFriendship` at `CrashPoint::OpAfterWalSync`, reopen, and assert that
   `lastRecovery().indexImagesApplied` is above zero and `verifyIndex` is Ok.
   **Files:** a test file of your own in `tests/storage`, suite `IndexCrash`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R IndexCrash --output-on-failure`
   Done when every `IndexCrash` test passes.

## Part 4: Lookups with and without the index

### How it works here

`findUser`, `friendsOf` and `isFriend` take a `LookupPath`. `Index` descends a tree through the
index buffer pool; `findUser` then reads the one data page the tree names. `Scan` reads record pages
in file order through the data buffer pool. Both return the same results, with friend ids ascending.
Neither reads the in-memory `Network` or the write path's location map. `DurableNetwork` passes all
of them through.

`graphstore_lookup` loads a seeded store with one `replaceAll`, draws one seeded sample of lookups,
and times each kind on each path on a freshly reopened store. It prints nanoseconds per lookup (min,
median, p99, max, total), the disk reads of both pools and a hash of the answers, and it fails if
the two paths disagree. `tools/lookup/lookup_time.sh` adds the machine lines. Results are in
[measurements.md](../measurements.md).

### Why this way

Comparing both paths in one program, on one store with one sample, leaves the index as the
difference. The answer hash shows that the fast path is not fast by being wrong. Pool read counts
show the page work apart from timing noise. The operating system cache is warm from the load,
because dropping it needs root, so a read counted here need not reach the drive. It is one
measurement on one machine, not a benchmark.

### Alternatives considered

- Timing against the in-memory `Network`. That compares memory with disk pages, not index with scan.
- Timing with a cold OS cache. Rejected: it needs root and a purge between runs.
- A micro-benchmark library. Rejected: only GoogleTest is allowed, and only for tests.
- Reporting a speed-up factor. Left out: both values are stated side by side.

### Interview questions

1. **What does the scan path cost as the store grows?**
   It reads record pages until it finds the answer, or all of them for `friendsOf`, so the work
   grows with the number of records.
2. **What does the index path cost?**
   One page per tree level, plus one data page for `findUser`, plus further leaves when a user's
   friends span several.
3. **Why report a median and p99 and not only a mean?**
   A few slow reads move a mean a lot. The median shows the usual case and p99 the tail.
4. **Why reopen the store before each run?**
   So one run does not inherit the pages another run left in the buffer pools. The pools do not
   start empty: open reads every record page, so the data pool still holds the last record pages
   open read (at most `cacheBytes`), and the index pool holds the index pages open read. The disk
   read counts of each run show what it still had to read.
5. **What do these numbers not tell you?**
   Cold-disk latency, behavior under concurrent load, or results on another machine.

### Exercises

1. **Goal:** for random ids, including unknown ones, assert that `Index` and `Scan` give equal
   results for all three lookups after a series of additions and removals.
   **Files:** a test file of your own in `tests/storage`, suite `IndexLookup`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R IndexLookup --output-on-failure`
   Done when every `IndexLookup` test passes.
2. **Goal:** run the lookup smoke test, then explain every field of one `lookup` line.
   **Files:** read `tools/lookup/lookup_bench.cpp` and `build/Testing/Temporary/LastTest.log`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M_003_S2_jjoa_bplx_lookupTimeSmoke --output-on-failure`
   Done when the smoke test passes and you can account for each field.
3. **Goal:** with `cacheBytes` of 8 pages and users with long names spread over more pages than
   that, compare the change in `poolStats().data.diskReads` for one `findUser` by each path.
   **Files:** a test file of your own in `tests/storage`, suite `IndexLookup`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R IndexLookup --output-on-failure`
   Done when the index path reads at most one data page and every `IndexLookup` test passes.
