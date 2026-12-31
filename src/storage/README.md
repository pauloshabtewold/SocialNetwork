# src/storage

Page store, built as `graphstore_storage`. Layers, bottom up:

- `Status`/`Result`, CRC32 and the page format.
- `shared_latch`: `SharedLatch`, the writer-preferring readers-writer latch.
- `file_util`: hardened open, the one sync helper `syncFile` and atomic replace by rename.
- `DiskManager` (one file of pages), `BufferPool` (size-limited page cache) and `SlottedPage`
  (variable-length records).
- `UserStore`: users and friendships in one file, written as a whole snapshot.
- `wal`: the write-ahead log of page images.
- `recovery`: the redo pass over that log.
- `btree`: `BTree`, a B+ tree of index pages that reaches them only through `NodeAccess`.
- `index_file`: the index meta page, the record digest and the build of `<path>.idx`.
- `durable_store`: `DurableStore`, which changes a store one logged operation at a time.
  Its lookups are in `durable_store_lookup.cpp`.
- `index_verify`: the check of `<path>.idx` against the records, behind
  `DurableStore::verifyIndex`.

`src/db` (`graphstore_db`) adapts `Network` to `UserStore` and `DurableStore` through
`Network`'s public API, so `src/graph` has no storage dependency.

## Invariants

- A page is `kPageSize` = 4096 bytes and starts with a 32-byte header: CRC32 over bytes
  [4, 4096), page type, page id, page LSN and reserved zero bytes. Integers are little-endian
  and encoded byte by byte (`page.h`).
- Every page read verifies the CRC32 and then the header page id. On any read error the output
  buffer is zero-filled, so a page that fails a check never reaches the caller.
- `BufferPool` holds a fixed number of frames: capacity in bytes divided by 4096, at least one.
  A pinned frame is never evicted; with every frame pinned a fetch returns `PoolFull`.
- Every open refuses with `IoError` a symlink as the last path component and anything that is
  not a regular file (FIFO, directory), before the file is read or truncated.
- Load rejects a page on which two records share a byte, and stops at the first record past the
  meta page's user or friendship count, naming that page.
- A dirty eviction victim whose write fails stays resident and dirty.
- The `BufferPool` destructor writes nothing. Pages reach disk through eviction, `flushPage`
  or `flushAll`.
- A durable mutation that returns Ok has its log record on stable storage.
- Log before data: with a log attached, a dirty page is written only after the log is durable
  up to that page's LSN.
- One log record per mutation, holding the full image of every page it changes, under one
  length and one CRC32. It applies as a whole or not at all.
- Log format version 2: the flags field of a record's header sets `kWalRecordMore` when more records
  of its group follow. A group is the records up to the first one without it; a single mutation
  is a group of one. Version 1 logs open with their flags read as zero, any other version is
  `UnsupportedFormat`, and any other flag bit is `Corruption`. A store opened on a version 1 log
  writes a fresh version 2 log before its first write.
- `WriteAheadLog::open` cuts the records of a trailing group that was never closed, after the
  torn-tail rule, and counts them in `groupRecordsCut`, so replay sees closed groups only and the
  next record reuses their LSNs.
- `applyBatch` writes a transaction as one group: every change is checked against the state the
  earlier ones leave before any page is touched, each record is synced before the next, and the
  pool frames take the images only after the closing record is synced, so the data file never
  holds a page of an open group. It pins at most the pool's frames minus `kTxnFrameReserve` pages
  of each pool, and defers its new pages until the group is built and claims their frames before
  the first record is written, so a transaction refused before it writes restores its in-memory
  index copy and leaves the store usable.
- A page LSN equals the LSN of the record holding the page's latest image. LSN 0 means never
  logged.
- All user pages come before all friendship pages.
- Index pages live in `<path>.idx` and carry `kIndexPageFlag` in their page id, in the page header
  and in the log image, which is how redo picks the file.
- The one record of a mutation holds its data and index pages, at most `kMaxDataImages` and
  `kMaxIndexImages` of them.
- After every mutation the index meta holds data page 0's LSN, the data meta counts and the record
  digest of the records.
- A snapshot removes `<path>.idx` and syncs the directory before it renames the new data file in.
- A snapshot save and a log reset write a temporary file, sync it, rename it over the old file
  and sync the directory.
- After an I/O error or failed sync inside a write, the durable store refuses every later write
  until it is reopened.
- Includes are spelled `storage/<file>.h` and `db/<file>.h`. No file under `src/graph` includes
  either.
- Only C++ standard and POSIX headers. `tools/ci/check_std_only.sh` enforces this.
- No global or static mutable state.
- Readers hold the store latch shared. They change only buffer pool bookkeeping and the frames
  they load, and may write back a dirty victim. Every other store field changes only with the
  latch held alone.
- Every read pin is released before a public read returns, so a writer holding the store latch
  alone finds no reader pins and the writer pool minimums (`kMaxDataImages`, `kMaxIndexImages`)
  still hold.
- Locks are taken in one order: store latch, one buffer pool mutex, log mutex.
- A loading frame is pinned by the thread reading it, so it is never an eviction victim.
- The store latch is not reentrant: no public method of `DurableStore` calls another that takes
  it.
- A lookup reader (`PoolNodeReader`) holds at most one index pin: it releases the previous one
  before every fetch, so a tree descent never needs a second index frame. A span from `view` dies
  at the next `view` or `read`.
- Log replay checks only the record CRC32 and LSN. It trusts the per-image checks of the scan in
  `WriteAheadLog::open`, which holds because replay runs only during recovery at open. A caller
  replaying records appended after open would have to check every image again.
- `openWithRows` hands out its rows only after the index digest check has used them.
- `findUser` allocates once, the `IndexValue` copy `BTree::find` returns; that holds only while a
  decoded name fits the small-string buffer of libc++ and libstdc++ (pinned by
  `tests/storage/alloc/lookup_alloc_test.cpp`).

## Decisions

- `pread`/`pwrite`, not `mmap`: the engine controls when and in which order pages are written,
  which the write-ahead log needs.
- Redo compares page LSNs. B+ tree pages share the log with record pages and have their own file
  and buffer pool, so the data file keeps format version 1 and `loadUsers` still reads it.
- The friendships tree holds keys only. Friendship records move (first friend page relocation,
  swap-remove), and a tree of their locations would log a leaf image for each moved record. The
  write path finds locations in an in-memory map that lookups never read.
- A full node splits in half, except the rightmost node of a level taking a key above all its keys.
  That node stays full: a leaf's sibling gets only that key, and an internal node moves the key up
  and its sibling gets only the inserted child. User ids arrive in order, so half splits would leave
  the users leaves half empty.
- Deletes never merge, borrow or free nodes.
- `kMaxIndexHeight` bounds the levels of a tree and with them the index pages one record holds.
  `replaceAll` works out the height a bulk build of its rows would have and refuses before any
  write, not after the snapshot has replaced the data file.
- A missing index, or one bound to other records, is rebuilt at open. A damaged one is an error,
  because rebuilding over it would hide disk damage.
- Index pages did not change the WAL format version: a flagged page id is a new use of the existing
  id field. Transaction groups did, to version 2.
- `kMaxDataImages`, `kMaxIndexImages`, `kMaxIndexHeight` and `indexCacheBytes` are design
  defaults, not measured optima.
- Full page images, not byte deltas or logical operations: redo is idempotent and repairs torn
  pages. Deltas would make the log smaller at the price of more recovery rules.
- No undo and no commit record. A transaction buffers its changes until commit, its records are
  marked as one group by the flags field, and no page of an unclosed group reaches the data file.
  A group of records, not one larger record, keeps the one-record torn-tail rule, at the cost of one
  sync per record of a multi-record commit.
- Replication ships closed log groups by LSN. A follower removes its index, appends the shipped
  records and replays them through the recovery path, then reopens its pools and rebuilds the
  index: the crash-safe path open already runs, at the cost of re-reading the follower store on
  every applied batch. A follower whose next LSN precedes the start of
  the leader log gets a copy of the data file.
- LSNs are a record counter carried in the log header, so they keep growing when the log is
  replaced.
- The log header and each record header are 32 bytes (`wal.h`).
- A checkpoint runs before a write once the log holds `checkpointRecords` records (default
  4096, a design default, not a measured optimum). It runs before the write, so Ok means only
  that this call's record is durable. `close` checkpoints too.
- Removing a friendship moves the last friendship record into the freed slot, so later friend
  pages are not rewritten.
- The store keeps format version 1: after a checkpoint `loadUsers` reads a durable store.
- One process per store, enforced by `flock` on `<path>.lock`. The lock file is never renamed.
- Sidecar files are `<path>.lock`, `<path>.wal` and the temporary `<path>.tmp` and
  `<path>.wal.tmp`, plus `<path>.idx` and `<path>.idx.tmp` of the index. `saveUsers` refuses
  with `InvalidArgument` when `<path>.wal` exists, and
  `loadUsers` returns `NeedsRecovery` when the `.wal` is longer than its header.
- Crash points (`DurableOptions::crashPoint`) stop each protocol at a named step, so tests can
  reach every step.
- CRC32, the IEEE variant, computed by slicing-by-8 with own tables: third-party code is not
  allowed. No hardware CRC instructions: their headers are outside the standard library, and the
  common ARM instruction computes another polynomial than the one on disk.
- LRU eviction among unpinned frames. The list is linked through the frame metadata, so pin and
  unpin allocate nothing.
- Lookups search a node in its pool frame (`NodeAccess::view`), with no page copy at any tree
  level; the cost is a pin held until the next node.
- Open reads and checks every record page even after a clean close. That is the corruption check
  at open, kept although it costs open time.
- Many readers or one writer per store, with writer preference. `std::shared_mutex` leaves the
  preference to the implementation, and a preference for readers lets looping readers starve a
  writer.
- A miss reads its page with the pool mutex released, so one `pread` and CRC32 check does not
  hold up readers of other pages. Fetches of the same page wait for that one read.
- `PoolFull` is returned at once. Waiting for a frame could deadlock a thread that holds a pin
  while it waits.
- Slotted pages: each record keeps a stable (page id, slot) address.
- One record per friend list entry. A list inside the user record would cap a user at
  (4056 - 28) / 8 = 503 friends.
- Errors are `Status` values: `std::expected` is C++23 and the engine is C++20.
- `syncFile` uses `F_FULLFSYNC` on Apple platforms and falls back to `fsync` when that call fails.
  Apple's fsync(2) says the drive may keep data in its cache after `fsync`; fcntl(2) documents
  `F_FULLFSYNC` as flushing it. Linux uses `fdatasync`, other systems `fsync`.

## Limits

- Until milestone 3 a save that failed or was interrupted could lose the previous store file.
  A save now writes a temporary file and renames it over the old one.
- Power loss is not tested. Durability against it rests on the documented behavior of
  `F_FULLFSYNC` (macOS) and `fdatasync` (Linux).
- The guarantee covers a process that crashes (`kill -9`), not damage to the disk. If the bytes
  after the last valid log record are longer than the largest record, or hold a later record with
  a valid CRC32 and a higher LSN, `WriteAheadLog::open` returns `Corruption`, the store does not
  open and the log is neither truncated nor reset. There is no repair tool.
- Otherwise those bytes count as a torn tail (the unsynced last record of a crash) and are cut.
  Damage that fits this description cannot be told from a torn tail, so a damaged confirmed
  record at the very end of the log is cut too.
- One writer at a time. Lookups wait while a mutation holds the latch, log sync included, and
  writers that arrive back to back can keep readers waiting.
- A dirty victim is written back with the pool mutex held, which stalls that pool for the write.
- A read pins one frame at a time and `verifyIndex` two, so a pool needs up to twice as many
  frames as there are reader threads. A reader that finds every frame pinned gets `PoolFull`.
- Symlinked parent directories are followed.
- A hard link at the store path is not detected. A save renames a new file into place, so the
  other link keeps the old bytes. Durable writes change the data file in place, which the link
  shares until a snapshot replaces it.
- No record update. `DurableStore` removes friendships only; there is no per-user edit or delete,
  though `replaceAll` replaces the whole store.
- Emptied friendship pages are not given back: single removals never shrink the file.
- The record digest is a sum of hashes. An index built for other records with the same digest,
  counts and bound LSN would be accepted at open; `verifyIndex` still finds it.
- Some code has no test:
  - `file_util.cpp`: the `EINTR` retry, the short-transfer continuation, the zero-byte `pwrite`
    guard, a failed `fstat` or `fcntl` flag change, a failed sync, directory open or rename, and
    the `F_FULLFSYNC` fallback, on a file or a directory.
  - `disk_manager.cpp`: a failed `pread`.
  - `buffer_pool.cpp`: `flushPage`, `newPage` when no frame can be claimed, a `PageGuard`
    move-assigned to itself, and `isDirty` on a page that is not resident.
  - `slotted_page.cpp`: a free-space end outside its allowed range, and a slot count too large
    for the page.
  - `user_store.cpp`, save: a file that cannot be created, a failed page allocation, flush or sync,
    and a record that does not fit an empty page.
  - `user_store.cpp`, load: a page 0 that cannot be read or has the wrong type or magic, a user page
    after a friendship page, an unexpected page type, a malformed user record, a friendship of an
    unknown user and a meta friendship count above the records found.
  - `wal.cpp`: a failed read, write or `ftruncate`, another format version or page size, a record
    with a matching CRC32 and an inconsistent image, and a record that changes after open.
  - `recovery.cpp`: a page read that fails with an I/O error.
  - `btree.cpp`: the rejection of a node with a wrong page id, page type, tree kind, level, entry
    count or height, a next-leaf cycle, a page reached twice and the rejection of bad insert or
    bulk build arguments.
  - `index_file.cpp`: an index meta page of another page type, a change asked of the read-only
    reader and the cleanup after a failed build.
  - `durable_store_lookup.cpp`: the checks of the page, slot and record a users tree value points
    at, and a malformed record met by a scan lookup.
  - `index_verify.cpp`: `verifyIndex` differences other than a missing friendship.
  - `durable_store.cpp`: a tree taller than `indexMaxHeight` at open, a mutation over an image
    limit, a removal whose key is not in the friendships tree, a lock failure other than a held
    lock, a missing data file beside a log with records, user ids out of order, a duplicate
    friendship or one naming an unknown user at open, and a real append or sync failure (poisoning
    is tested through crash points).
  - `user_store.cpp`, snapshot: a failed removal of `<path>.idx`.
  - `network_store.cpp`: a failed save and the dropping of an unknown friend id.
  - `status.cpp` and `status.h`: `codeName`, and a `Result` built from an ok status.
