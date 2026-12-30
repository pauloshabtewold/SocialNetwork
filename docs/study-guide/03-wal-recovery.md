# GraphStore study guide, part 3: write-ahead log and crash recovery

This guide covers milestone 3: the durable store in `src/storage`, its `Network` wrapper in
`src/db` and the kill -9 harness in `tools/crash`. Each part says how the code works, why it was
built that way, what else was considered, likely interview questions with answers, and
exercises to code yourself. Read [part 2](02-storage-engine.md) first, and run the quickstart in
the README so a configured `build` directory exists. Tests you write go in files of your own
under `tests/storage`. Measured results are in [measurements.md](../measurements.md).

## Part 1: The write-ahead log and the durability point

### How it works here

`WriteAheadLog` (`src/storage/wal.h`) owns the file `<store>.wal`. It starts with a 32-byte
header: the magic `GRAPHWAL`, a format version (2 since milestone 10; version 1 logs still open),
the page size, a start LSN and a CRC32. Records follow. Each has a 32-byte header (CRC32, length,
LSN, image count and, in version 2, a flags field) and then 1 to `kWalMaxImages` images, each a
page id and the 4096 bytes of that page. The limit is a design default: 8 in milestone 3, and
`kWalMaxImages = kMaxDataImages + kMaxIndexImages` (24) in milestone 4, where index pages join
the record (see [part 4](04-btree-index.md)).
Record number i in the file, counting from zero, has LSN start + i.
One length and one CRC32 cover the whole record.

A mutation builds its changed pages in scratch buffers, stamps them with the next LSN, seals
their checksums and calls `append` and then `flushTo`. `flushTo` calls `syncFile`
(`src/storage/file_util.cpp`), which uses `F_FULLFSYNC` on macOS with `fsync` as fallback,
`fdatasync` on Linux and `fsync` elsewhere. The call returns Ok only after that sync. This is the
durability point. Only then are the new bytes copied into the buffer pool frames.

`BufferPool::attachLog` adds the second half of the rule. Before it writes a dirty page, the pool
reads the page LSN and calls `flushTo` if the log is not yet durable that far. A page whose LSN
the log never issued is refused with `Corruption`.

`open` reads records in order and stops at the first one that is short, has a bad length or image
count, fails its CRC32 or has the wrong LSN. If the bytes from there to the end of the file are
longer than the largest record, or hold a later record with a valid CRC32 and a higher LSN, that
is damage and not a torn tail: `open` returns `Corruption` and leaves the file unchanged.
Otherwise it truncates the file there and syncs it.

### Why this way

A successful `write` only reaches the operating system's cache, so the confirmation has to wait
for a sync. Logging before applying means a page can never reach the data file without a durable
record able to rebuild it. Full page images make replaying a record harmless however often it
happens, and they repair a page that was half written. A single checksum over the record makes one
record all-or-nothing, and a flag bit set on every record of a transaction but its last joins
those records into a group that replays only once it is closed (see
[part 8](08-transactions.md)). Because a write is
confirmed only after its record is synced, a torn record at the end of the log was never
confirmed, so cutting it loses nothing that was promised.

### Alternatives considered

- A logical operation log replayed over a snapshot, as Redis does with its append-only file.
  Rejected: recovery and the milestone 4 B+ tree need page-level redo.
- Byte-range deltas with a full image on the first touch after a checkpoint, as PostgreSQL does.
  Deferred: more rules, worth it only if measurements show that log volume matters.
- Separate commit records. Rejected: more states to recover; milestone 10 marks that a group
  continues in each record's flags instead ([part 8](08-transactions.md)).
- Undo information in the style of ARIES. Still not needed: a transaction buffers its changes
  until commit, and no page of an unclosed group reaches the data file.
- Retrying a failed sync. Rejected: the operating system may already have dropped the data, so
  the store is poisoned and must be reopened.

### Interview questions

1. **When is a change durable?**
   When the call returns Ok. By then its log record has been appended and synced. The data file
   may still hold the old page.
2. **Why `F_FULLFSYNC` and not just `fsync` on macOS?**
   Apple's fsync(2) says the drive may keep data in its cache after `fsync`. `F_FULLFSYNC` asks
   the drive to flush it. Power loss itself is not tested here.
3. **Why does the LSN come from a counter and not the byte offset?**
   The log file is replaced at every checkpoint, so offsets start over. Page LSNs must keep
   growing, so the header carries the start LSN.
4. **How does a multi-page change stay atomic without a commit record?**
   A single change is one record with one length and one CRC32: a record cut short fails the
   check, and none of its images is applied. A transaction too large for one record is a group
   whose records all but the last carry a flag; open cuts a group that was never closed, so none
   of its records is replayed.
5. **How does `open` tell a torn tail from damage?**
   Only the last, unsynced record can be torn. More bytes than one record can hold, or a later
   valid record, mean something else went wrong, so `open` returns `Corruption` and cuts nothing.
   Damage to the very last record looks like a torn tail and is cut.

### Exercises

1. **Goal:** write three records to a fresh log, cut the file at a byte of your choice inside the
   last one, and predict how many records reopen and what size the file has afterwards.
   **Files:** a test file of your own in `tests/storage`, suite `WriteAheadLog`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R WriteAheadLog --output-on-failure`
   Done when your prediction is asserted and every `WriteAheadLog` test passes.
2. **Goal:** flip one byte of the log header after the magic and expect `Corruption`, then break
   the magic and expect `NotAGraphStoreFile`. Explain in a comment why the two differ.
   **Files:** a test file of your own in `tests/storage`, suite `WriteAheadLog`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R WriteAheadLog --output-on-failure`
   Done when every `WriteAheadLog` test passes.
3. **Goal:** show that evicting a dirty page syncs the log first, and that a page with an LSN the
   log never issued cannot be written.
   **Files:** a test file of your own in `tests/storage`, suite `LogBeforeData`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R LogBeforeData --output-on-failure`
   Done when every `LogBeforeData` test passes.

## Part 2: Redo recovery, page LSNs and torn pages

### How it works here

`DurableStore::open` takes the lock, opens the data file with `openForRecovery`, which accepts a
file that ends inside a page, and opens the log. If the log holds records, or a torn tail was
cut, `recoverStore` (`src/storage/recovery.cpp`) replays them in LSN order. For each image it
reads the page. When the read succeeds and the page LSN is at least the record LSN, the image is
skipped. Otherwise, including a checksum failure, a hole of zeros or a short page, the image is
written. An image for the page just past the end extends the file; a larger page id is
`Corruption`. The data file is synced, and the log is then replaced by an empty one that starts at
the next LSN. Since milestone 4 an image of an index page goes to `<store>.idx` by the same rule,
and that file is synced too (see [part 4](04-btree-index.md)).

After that the store reads every page through the buffer pool to build its in-memory index. A page
that still fails its checksum, or carries an LSN at or above the log's next LSN, makes `open`
return `Corruption`. `lastRecovery` reports what the replay did.

### Why this way

Comparing LSNs makes redo idempotent, so a crash during recovery is handled by running recovery
again. Any page being written when the process died was dirtied after the last log reset, so the
retained log holds an image of it. A page that is still bad after the replay was therefore never
covered, and the store says so instead of guessing. A page LSN ahead of the log means the log was
lost or swapped; new records would then be skipped as already applied, so `open` refuses.
Recovery uses the disk manager directly, without a buffer pool, so nothing is cached across the
pass.

### Alternatives considered

- Replaying every image regardless of the page LSN. It gives the same end state but writes pages
  that are already current.
- Repairing only pages whose checksum fails. Rejected: an intact old page also needs its newer
  image.
- Ignoring a page that no image covers. Rejected: that hides data loss.
- Keeping the log after recovery. Rejected: the reset leaves one known starting state.

### Interview questions

1. **What is a torn page and how is it repaired?**
   A page write that stopped part way, leaving a mix of old and new bytes. Its checksum fails, and
   the full image in the log overwrites it.
2. **Why is redo safe to run twice?**
   After the first pass the page LSN is at least the record LSN, so the image is skipped.
3. **Why is there no undo phase?**
   A record is logged only for a whole operation, and open cuts a trailing group that was never
   closed before redo runs, so there is still no half-finished transaction to roll back.
4. **What if the crash hits between replay and the log reset?**
   The old log is still there. The next open replays it again and skips what is already applied.
5. **Why scan every page after recovery?**
   It finds damage the log did not cover and LSNs ahead of the log, and it builds the index that
   mutations use to find their records.

### Exercises

1. **Goal:** log some changes, keep a copy of the log, then checkpoint. Tear one page in a copy of
   the data file, cut that copy inside its last page, run `recoverStore` and name the image that
   repaired each.
   **Files:** a test file of your own in `tests/storage`, suite `Recovery`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R Recovery --output-on-failure`
   Done when every `Recovery` test passes.
2. **Goal:** run `recoverStore` twice on copies of the same files and show why the second report has
   no applied image.
   **Files:** a test file of your own in `tests/storage`, suite `Recovery`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R Recovery --output-on-failure`
   Done when every `Recovery` test passes.
3. **Goal:** patch a data page to carry an LSN at or above the log's next LSN, reseal it, and
   explain why `open` must refuse.
   **Files:** a test file of your own in `tests/storage`, suite `DurableStore`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R DurableStore --output-on-failure`
   Done when every `DurableStore` test passes.

## Part 3: Checkpoints and atomic replacement

### How it works here

A checkpoint flushes every dirty page, syncs the data file (and, since milestone 4, the index
file), writes an empty log to
`<store>.wal.tmp`, syncs it, renames it over the log and syncs the directory. It runs before a
write when the log already holds `checkpointRecords` records (default 4096), on `close`, and at
the start of `replaceAll`.

Snapshot saves use the same pattern (`writeSnapshotAtomically` in `src/storage/user_store.cpp`):
write `<store>.tmp`, sync, rename over the store, sync the directory. `replaceAll` checkpoints and
then saves a snapshot this way. A stale temporary file is unlinked first and the new one is
created with `O_EXCL`.

`open` takes an exclusive `flock` on `<store>.lock`, so a second handle or process gets
`IoError`. The kernel releases the lock when the process dies.

`DurableOptions::crashPoint` names one step of these protocols. Reaching it returns `IoError` and
poisons the handle. The destructor writes nothing, so the files stay as they were at that step.

### Why this way

A rename within one directory is atomic, so the name refers to the whole old file or the whole new
one. The directory sync makes the rename itself survive. The old log stays in place until the
rename and is redundant once the data file is synced, so a crash at any earlier step only means
replaying it again. The checkpoint bound limits both the log size and the work at the next open.
Running it before the next write, not after the last one, keeps Ok tied to one thing: the record
of this call is durable. The lock file exists because the data file and the log are replaced by
rename, and a lock needs a file that keeps its inode.

### Alternatives considered

- Truncating the log in place and rewriting its header. Rejected: a torn header cannot be told
  from corruption.
- Checkpointing by time or by log bytes. A record count bounds the same things and is easy to
  test; 4096 is a design default, not a measured optimum.
- Locking the data file. Rejected: the rename would leave the lock on the old inode.
- Testing crashes with random kills only. They rarely hit a particular step, so the named crash
  points cover each one.

### Interview questions

1. **Why sync the directory after a rename?**
   Syncing a file does not make its directory entry durable. Linux fsync(2) says so.
2. **What does a crash leave if it hits before the rename during a save?**
   The old store, plus a temporary file that the next save unlinks.
3. **What bounds recovery work?**
   The number of records in the log, which a checkpoint caps at `checkpointRecords`.
4. **Why does a failed sync poison the store?**
   A later sync could succeed although the data from the failed one is gone. Refusing further
   writes forces a reopen, which recovers from what is really on disk.
5. **Why can a `kill -9` not leave a stale lock?**
   The lock belongs to the open file description, and process exit closes every descriptor.

### Exercises

1. **Goal:** kill a child process in the middle of `saveUsers` and show that the store loads as
   either the old rows or the new rows.
   **Files:** a test file of your own in `tests/storage`, suite `AtomicSave`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R AtomicSave --output-on-failure`
   Done when every `AtomicSave` test passes.
2. **Goal:** for each checkpoint crash point, write down which data file and log you expect, then
   assert it after the simulated crash.
   **Files:** `tests/storage/durable_crash_test.cpp`, adding assertions to `M_002_S15` on a branch of
   your own. The fixture class lives in this file, so the assertions go here.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R DurableCrash --output-on-failure`
   Done when every `DurableCrash` test passes.
3. **Goal:** open a store with `checkpointRecords` set to 4, predict the largest
   `logRecordCount` seen across many writes, and assert it.
   **Files:** a test file of your own in `tests/storage`, suite `DurableStore`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R DurableStore --output-on-failure`
   Done when every `DurableStore` test passes.

## Part 4: Durable mutations and the kill -9 harness

### How it works here

`DurableStore` offers `addUser`, `addFriendship`, `removeFriendship` and `replaceAll`. It keeps an
index in memory: the user pages, the friend pages and the location of every friendship record. A
mutation touches only the pages it changes and writes them as one record. User pages must precede
friend pages in the file, so when the last user page is full, the first friend page is copied to a
new page at the end and its slot becomes a user page; an empty one is reformatted in place.
Friendship records append to the last non-empty friend page. Removal swaps the last friendship
record into the freed slot and pops the last slot.

`DurableNetwork` (`src/db/durable_network.h`) calls the store first and changes the in-memory
`Network` only after Ok.

`graphstore_crash` (`tools/crash/crash_harness.cpp`) has a `write` and a `verify` mode. The writer
logs `A <seq> <op>` to `ops.log` before each call and `C <seq>` after it returned Ok.
`kill9_loop.sh` kills the writer at seeded random moments and runs `verify`, which replays the
confirmed lines into a model and compares it with the reopened store. The one unconfirmed
operation may be present or absent; anything else is a mismatch.

### Why this way

Copying one friend page costs one extra image and keeps the version 1 page order that `loadUsers`
checks. Swap-remove keeps a removal to a few pages; keeping the order would rewrite every later
friend page. Friendships are a set in `Network`, so only the order of a user's friend list can
change. Applying to memory after Ok leaves the `Network` untouched when a write fails. The harness
kills from a shell script, so the kill is plainly a real `kill -9` against the same program a user
runs, and a `C` line means exactly that the API confirmed the change.

### Alternatives considered

- A new format version with a page directory. Rejected: a second decoder, and the version 1
  loader would no longer read the store.
- Shifting records down on removal to keep their order. Rejected: many pages per record.
- A C++ driver that forks and kills. Rejected: the kill would be hidden in code.
- Logging the operation to `ops.log` only after the call. Rejected: a kill between the two would
  leave a change that the verifier cannot explain.

### Interview questions

1. **Why is one operation allowed to be either present or absent after a kill?**
   It was never confirmed. The process may have died before or after its record was synced.
2. **Why is a completed `write` to `ops.log` enough, without a sync?**
   `kill -9` ends the process but keeps the operating system's cache. This would not hold for a
   power loss.
3. **What does the kill -9 loop not prove?**
   Durability across power loss or drive failure. It covers a process that dies.
4. **Why must the in-memory index be updated carefully when a friend page moves?**
   Every record on it gets a new location. A stale entry would later overwrite or remove the wrong
   record.
5. **Why does `DurableNetwork` take ids and not names?**
   `Network::addConnection` matches a name by the last hit, so a name can be ambiguous.

### Exercises

1. **Goal:** with friend pages present, add users until the last user page is full, then follow
   where the first friend page went and check that its friendships are all still there.
   **Files:** a test file of your own in `tests/storage`, suite `DurableStore`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R DurableStore --output-on-failure`
   Done when every `DurableStore` test passes.
2. **Goal:** run the kill -9 smoke test, then explain every field of one round line, including
   `inflight` and `resolved`.
   **Files:** read `tools/crash/kill9_loop.sh` and `build/Testing/Temporary/LastTest.log`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M_003_S5_rzxd_kill9Smoke --output-on-failure`
   Done when the smoke test passes and you can account for each field.
3. **Goal:** make `verify` catch a loss. Write some changes into a new directory with
   `build/tools/crash/graphstore_crash write <dir> --seed 1 --max-ops 20`, append the lines
   `A 21 U 0 1990 10000 ghost` and `C 21` to `<dir>/ops.log`, and run `verify <dir>`. Predict
   the message first.
   **Files:** a scratch directory of your own; `tools/crash/crash_harness.cpp` to read.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M_003_S6_rzxd_verifyDetectsLoss --output-on-failure`
   Done when you saw the `MISMATCH` line and the committed test passes.
