# GraphStore study guide, part 2: storage engine

This guide covers milestone 2: the page store in `src/storage` and the adapter in `src/db`. Each
part says how the code works, why it was built that way, what else was considered, likely
interview questions with answers, and exercises to code yourself. Run the quickstart in the
README first, so a configured `build` directory exists before you try the Check commands. Tests
you write go in files of your own under `tests/storage`; the glob there picks them up.

## Part 1: Pages and checksums

### How it works here

A store file is a sequence of pages of `kPageSize` = 4096 bytes (`src/storage/page.h`). Every
page starts with a 32-byte header. In order it holds a CRC32 of bytes [4, 4096), the page type,
the page id and the page LSN, which is 0 in a snapshot file; a durable
store (milestone 3) puts there the LSN of the log record that last changed the page. The other
header bytes are reserved and zero. The offset of each field is listed in `page.h`. `putU16`,
`putU32`, `putU64` and their getters write integers in
little-endian order one byte at a time. `initPage` zeroes a page and sets its type and id,
`sealChecksum` stores the CRC32 and `checksumMatches` verifies it.

`src/storage/crc32.cpp` computes the IEEE variant of CRC32 with a lookup table built at compile time.
`crc32Init`, `crc32Update` and `crc32Final` give the same result in pieces. The CRC32 of the
ASCII digits 1 to 9, written in order, is the published check value 0xCBF43926, asserted in
`tests/storage/crc32_test.cpp`.

### Why this way

Fixed-size pages make a page's offset a multiplication (id times 4096), and the page is the unit
of reading, caching and checking. 4096 bytes is a design choice that matches the common OS page
size; it was not tuned by measurement. The checksum turns damaged bytes into an error. The page
id in the header catches a valid page written at the wrong offset, which a checksum alone
accepts. The LSN and type fields are there so milestone 3 recovery and milestone 4 B+ tree pages
fit without a format change. Byte-wise encoding avoids alignment and strict-aliasing undefined
behavior and keeps the file layout independent of the host.

### Alternatives considered

- Casting a struct over the page buffer. Rejected: alignment, padding, aliasing and byte order
  would decide the file format.
- zlib's CRC. Rejected: the engine uses only the standard library and the operating system.
- Slicing-by-8, taken: `crc32.cpp` folds eight bytes per step through eight tables built at
  compile time, composing each word from single bytes, and gives the same IEEE values.
  Hardware CRC instructions stay rejected: their intrinsic headers are outside the standard
  library, and the common ARM instruction computes CRC32C, not the IEEE polynomial on disk.
- A cryptographic hash. It targets deliberate tampering; this check targets accidental damage.

### Interview questions

1. **What does the page checksum protect against, and what not?**
   It detects accidental damage, including any single flipped bit, when the page is read. It
   does not repair anything, and it does not stop someone who edits a page and recomputes the
   CRC32.
2. **Why store the page id inside the page?**
   A write can land at the wrong offset with a perfectly good checksum. `DiskManager::readPage`
   compares the header id with the requested id and returns `Corruption` when they differ.
3. **Why does an all-zero page fail verification?**
   The CRC32 of bytes [4, 4096) of zeros is not 0, while the stored field is 0. A hole or a
   never-written page is therefore rejected (`page.h`).
4. **Why little-endian byte by byte?**
   The layout is then defined by the code, not by the compiler or CPU, and no unaligned
   pointer is ever dereferenced.
5. **How do you know your CRC32 is right?**
   The variant has a published check value: the ASCII digits 1 to 9 in order give 0xCBF43926.
   `tests/storage/crc32_test.cpp` asserts it for one call and for split updates.

### Exercises

1. **Goal:** add a test that compares `crc32` with a bit-at-a-time version you write yourself, over
   buffers from a seeded `std::mt19937`.
   **Files:** a test file of your own in `tests/storage`, suite `Crc32`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R Crc32 --output-on-failure`
   Done when every `Crc32` test passes.
2. **Goal:** add a test that flips each bit of a short buffer in turn and expects a different CRC32.
   **Files:** a test file of your own in `tests/storage`, suite `Crc32`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R Crc32 --output-on-failure`
   Done when every `Crc32` test passes.
3. **Goal:** add `describePage`, returning a page's type number and id as a string, and test it.
   **Files:** `src/storage/page.h`, `src/storage/page.cpp` and a test file of your own, suite `Page`.
   **Check:** `cmake --build build -j2 && build/tests/storage/graphstore_storage_tests --gtest_filter='Page.*'`
   Done when every `Page` test passes.

## Part 2: Disk manager and durability

### How it works here

`DiskManager` (`src/storage/disk_manager.h`) owns one file descriptor and is move-only, so the
descriptor is closed exactly once. It opens a file in one of three modes: create (which
truncates), read-write or read-only. Every open refuses with `IoError` a symlink as the last
path component and anything that is not a regular file, such as a FIFO or a directory; symlinked
parent directories are followed and hard links are not detected. A size that is not a multiple
of 4096 is refused too. Page N
lives at byte offset N times 4096. `readPage` and `writePage` loop over `pread` and `pwrite`,
retrying `EINTR` and continuing short transfers. `writePage` stamps the CRC32 first. `readPage`
checks the CRC32, then the page id, and zero-fills the output on any error. `allocatePage` only
hands out the next id; the file grows when that page is written.

`sync` is the one durability call. On Apple platforms it uses `fcntl(F_FULLFSYNC)` and falls back
to `fsync` if that fails; on Linux it uses `fdatasync`; elsewhere `fsync`.

### Why this way

With `pread` and `pwrite` the engine decides when and in what order each page is written. A
write-ahead log depends on that: the log record must be durable before the data page. A
successful write only hands data to the operating system, so durability needs a sync. Apple's
fsync(2) says the drive may keep the data in its cache after `fsync` and points to
`F_FULLFSYNC`, which fcntl(2) documents as flushing the drive's buffered data to permanent
storage. fcntl(2) also says `F_FULLFSYNC` is implemented on HFS, MS-DOS (FAT), UDF and APFS; it
can fail elsewhere, hence the fallback.

### Alternatives considered

- `mmap`. Rejected: the kernel chooses when dirty pages are written back, and I/O errors arrive
  as signals, not return values.
- `std::fstream`. Rejected: it has no way to sync to the drive.
- `O_SYNC` or a sync after every page. Rejected: a save needs durability once, at the end.

### Interview questions

1. **Why `pread` and `pwrite` rather than `lseek` plus `read`?**
   Each call carries its own offset, so there is no shared file position to get wrong, even with
   several threads reading at once.
2. **Is data durable when `writePage` returns?**
   No. It may sit in the OS cache or the drive cache. `saveUsers` calls `flushAll` and then
   `sync`, and reports success only when both succeed.
3. **What happens if the program dies during a save?**
   The file was truncated when the save opened it, so the previous store is lost. A later load
   rejects the partial file through its size, checksum or record count checks. Milestone 3 adds
   the write-ahead log that fixes this.
4. **Which parts of this code are not tested?**
   The branches below have no test. Several, such as the `EINTR` retry and the `F_FULLFSYNC`
   fallback, need fault injection.
   - `disk_manager.cpp`: the `EINTR` retry, the short-transfer continuation, a file that ends inside a
     page, the zero-byte `pwrite` guard, a failed `fstat`, `fcntl` flag change,
     `pread` or sync, and the `F_FULLFSYNC` fallback.
   - `buffer_pool.cpp`: `flushPage`, `newPage` when no frame can be claimed, a `PageGuard`
     move-assigned to itself, and `isDirty` on a page that is not resident.
   - `slotted_page.cpp`: a free-space end outside its allowed range, and a slot count too large
     for the page.
   - `user_store.cpp`, save: a file that cannot be created, a failed page allocation, flush or sync,
     and a record that does not fit an empty page.
   - `user_store.cpp`, load: a page 0 that cannot be read or has the wrong type or magic, a user page
     after a friendship page, an unexpected page type, a malformed user record, a friendship of an
     unknown user and a meta friendship count above the records found.
   - `network_store.cpp`: a failed save and the dropping of an unknown friend id.
   - `status.cpp` and `status.h`: `codeName`, and a `Result` built from an ok status.
5. **Does `sync` make a newly created file fully durable?**
   It syncs the file only. The code does not sync the parent directory, so it makes no promise
   that a new directory entry survives a power loss.

### Exercises

1. **Goal:** add a test that moves a `DiskManager` into another and reads back a page written before the
   move.
   **Files:** a test file of your own in `tests/storage`, suite `DiskManager`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R DiskManager --output-on-failure`
   Done when every `DiskManager` test passes.
2. **Goal:** add a test that opens a store read-only and expects `writePage` on an existing page to
   return `IoError`.
   **Files:** a test file of your own in `tests/storage`, suite `DiskManager`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R DiskManager --output-on-failure`
   Done when every `DiskManager` test passes.
3. **Goal:** add `syncCount`, the number of successful `sync` calls, keep it correct across moves, and
   test it.
   **Files:** `src/storage/disk_manager.h`, `src/storage/disk_manager.cpp` and a test file of your own, suite
   `DiskManager`.
   **Check:** `cmake --build build -j2 && build/tests/storage/graphstore_storage_tests --gtest_filter='DiskManager.*'`
   Done when every `DiskManager` test passes.

## Part 3: Buffer pool

### How it works here

`BufferPool` (`src/storage/buffer_pool.h`) takes a `DiskManager` and a capacity in bytes and
keeps that many bytes divided by 4096 frames, at least one, in one `std::vector`. An
`unordered_map` finds the frame of a page id. `fetchPage` and `newPage` return a `PageGuard`
that pins the page and unpins it when destroyed. Unpinned frames are linked in
least-recently-used order through previous and next frame ids stored in each frame's metadata,
so moving or evicting a frame takes constant time and pinning or unpinning allocates nothing. A
free frame is used before anything is evicted. A dirty victim is written first;
if that write fails, it stays resident and dirty and the error is returned. With every frame
pinned the result is `PoolFull`. `flushAll` writes dirty pages in ascending page id order. The
destructor writes nothing. A store save or load uses `kDefaultStoreCacheBytes` = 64 * 4096
bytes, that is 64 frames (`src/db/network_store.h`).

Every method may be called from several threads. One mutex per pool guards the page table, the
frame metadata, the LRU list, the free list and the counters. A miss reads its page with that
mutex released, into a frame marked as loading (part 5).

### Why this way

The requirement is a memory cache with a size limit, so the limit is stated in bytes and never
exceeded: when no frame can be freed, the fetch fails. The guard ties unpinning to scope, so an
early return cannot leave a page pinned. A destructor cannot report a failed write, so writing
there would turn an I/O error into silent data loss. All state belongs to the instance, so
milestone 5 could make the pool safe for threads with a mutex of its own.

### Alternatives considered

- Relying on the OS page cache alone. Rejected: the engine would control neither its size nor
  its write order.
- Clock (second chance) replacement. Cheaper on a hit, but only approximates LRU.
- LRU-K. Resists sequential scans flushing hot pages, at the cost of more bookkeeping.
- Manual `pin` and `unpin` calls. Rejected: one missed path leaks a frame.

### Interview questions

1. **What does a pin mean?**
   The page is in use and its frame must not be reused. The count allows several guards on one
   page; the frame becomes evictable when the count returns to zero.
2. **How is LRU eviction constant time?**
   The list holds only unpinned frames, oldest first, and each frame stores its iterator, so
   removal needs no search. The victim is the front element.
3. **When does LRU behave badly?**
   A sequential scan larger than the pool evicts every page before it is used again, including
   pages that were frequently used.
4. **What happens when writing a dirty victim fails?**
   The fetch or `newPage` returns that error. The victim keeps its frame, bytes and dirty flag,
   so no change is lost.
5. **Is the pool thread safe?**
   Yes, since milestone 5. The pool has its own mutex. A miss reads from disk outside it, on a
   pinned frame marked as loading, and other fetches of that page wait for the read. Page bytes
   are written only by the loading thread or by a caller holding the only pins.
   [Part 5](05-concurrency.md) explains it.

### Exercises

1. **Goal:** add a test where a one-frame pool fetches two pages in turn and `stats()` shows misses and
   no hits.
   **Files:** a test file of your own in `tests/storage`, suite `BufferPool`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R BufferPool --output-on-failure`
   Done when every `BufferPool` test passes.
2. **Goal:** add `pinnedCount`, the number of frames with a pin, and test it with guards that go out of
   scope.
   **Files:** `src/storage/buffer_pool.h`, `src/storage/buffer_pool.cpp` and a test file of your own, suite
   `BufferPool`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R BufferPool --output-on-failure`
   Done when every `BufferPool` test passes.
3. **Goal:** add `hitRate` to `Stats`, returning 0 before any fetch, and test it.
   **Files:** `src/storage/buffer_pool.h` and a test file of your own, suite `BufferPool`.
   **Check:** `cmake --build build -j2 && build/tests/storage/graphstore_storage_tests --gtest_filter='BufferPool.*'`
   Done when every `BufferPool` test passes.

## Part 4: Slotted pages, record layout and the store path

### How it works here

After the page header a slotted page holds the slot count and then the free-space end, 2 bytes
each. From byte 36 comes a slot array of 4 bytes per record (offset and length). Records are
packed from the end of the page downward (`src/storage/slotted_page.h`). The largest record is
4096 - 36 - 4 = 4056 bytes. `read` checks every bound and returns a `Status` for a bad slot.
`validate` also rejects a page on which two records share a byte; without that check every slot
of a crafted page could name the same bytes and load would copy them once per slot.

A user record is id, birth year, zip and name length followed by the name: 28 bytes plus the
name, so a name is at most 4056 - 28 = 4028 bytes (`src/storage/user_store.h`). A friendship
record is user id and friend id, one per friend list entry. Page 0 is a meta page with the magic
`GRAPHSTR`, the format version, the page size and both record counts. All user pages follow,
then all friendship pages.

`saveUsersToStore` (`src/db/network_store.cpp`) turns the `Network` into rows. `saveUsers`
checks every record size before opening the file, writes through a `BufferPool`, flushes and
syncs. `loadUsers` checks the meta page, page order, slot layout, record shapes, friendship
owners and record totals, stops at the first record past the meta page's user or friendship
count, and returns no rows on any error. `loadUsersFromStore` then adds the users with the
`readUsers` rules: it stops at an id that is not its position and drops unknown friend ids. It
writes one diagnostic line for the mismatched id and one for each dropped friend id. Posts are
not stored.

### Why this way

Slotted pages hold variable-length records and give each a stable (page id, slot) address that
an index can point at. Separate friendship records keep a user record bounded by its name; a
list inside the record would cap a user at (4056 - 28) / 8 = 503 friends. The magic and version
reject a file that is not a store, and the record counts expose a save that stopped part way.
The adapter lives in `src/db`, so `Network`'s API and `src/graph` are unchanged and the storage
library knows nothing about the graph.

### Alternatives considered

- Fixed-size records. Rejected: names vary in length, so space is wasted or names are capped.
- Friend list inside the user record. Rejected for the 503-friend cap.
- Overflow page chains for large records. Deferred: nothing in this milestone needs them.
- Writing to a temporary file and renaming it. It is part of a durability design that milestone 3
  owns.
- SQLite, LMDB or RocksDB. Rejected: the engine is the point of the project and allows no
  third-party code.

### Interview questions

1. **Why do the slot array and the records grow toward each other?**
   One free gap serves both, so no split between slot space and record space has to be chosen
   in advance.
2. **How would you add delete?**
   Mark the slot empty so later slot numbers stay valid, then compact the record bytes and
   update offsets. The code has neither: a save rewrites the whole file.
3. **Why read every record before adding any user?**
   A damaged or foreign file then changes nothing in the `Network`. Only the id-position and
   unknown-friend rules can leave a partial result, as in `readUsers`.
4. **What does load report for a file that is not a store?**
   `NotAGraphStoreFile` for an empty file, a size that is not a whole number of pages, or a
   valid page 0 with the wrong type or magic. A file of whole pages whose page 0 fails the
   checksum is reported as `Corruption`.
5. **Why can a save run with a one-frame pool?**
   The writer holds one page at a time and releases it when full, so the pool can always evict
   the previous one.

### Exercises

1. **Goal:** add a test that inserts an empty record into a formatted page and reads it back.
   **Files:** a test file of your own in `tests/storage`, suite `SlottedPage`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R SlottedPage --output-on-failure`
   Done when every `SlottedPage` test passes.
2. **Goal:** add a test that a user with an empty name and a repeated friend id round-trips through
   `saveUsers` and `loadUsers`.
   **Files:** a test file of your own in `tests/storage`, suite `UserStore`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R UserStore --output-on-failure`
   Done when every `UserStore` test passes.
3. **Goal:** add a test that a one-way friend list is still one-way after `saveUsersToStore` and
   `loadUsersFromStore`.
   **Files:** a test file of your own in `tests/storage`, suite `NetworkStore`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R NetworkStore --output-on-failure`
   Done when every `NetworkStore` test passes.
