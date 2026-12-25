# src/storage

Page store, built as `graphstore_storage`. Layers, bottom up: `Status`/`Result`, CRC32, the
page format, `DiskManager` (one file of pages), `BufferPool` (size-limited page cache),
`SlottedPage` (variable-length records) and `UserStore` (users and friendships in one file).
`src/db` (`graphstore_db`) adapts `Network` to `UserStore` through `Network`'s public API, so
`src/graph` has no storage dependency.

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
- Includes are spelled `storage/<file>.h` and `db/<file>.h`. No file under `src/graph` includes
  either.
- Only C++ standard and POSIX headers. `tools/ci/check_std_only.sh` enforces this.
- No global or static mutable state, so milestone 5 can add per-frame latches.

## Decisions

- `pread`/`pwrite`, not `mmap`: the engine controls when and in which order pages are written,
  which the milestone 3 write-ahead log needs.
- The page LSN is reserved for milestone 3 redo, and the page type field lets milestone 4 keep
  B+ tree pages in the same file and pool.
- CRC32, the IEEE variant, with an own lookup table: third-party code is not allowed.
- LRU eviction among unpinned frames.
- Slotted pages: each record keeps a stable (page id, slot) address.
- One record per friend list entry. A list inside the user record would cap a user at
  (4056 - 28) / 8 = 503 friends.
- Errors are `Status` values: `std::expected` is C++23 and the engine is C++20.
- `sync` uses `F_FULLFSYNC` on Apple platforms and falls back to `fsync` when that call fails.
  Apple's fsync(2) says the drive may keep data in its cache after `fsync`; fcntl(2) documents
  `F_FULLFSYNC` as flushing it. Linux uses `fdatasync`, other systems `fsync`.

## Limits

- A save is not crash-safe. A save that is interrupted, or fails for any reason after the file
  is opened, loses the previous store file until milestone 3. A record over the size limit is
  rejected before the file is opened.
- `sync` flushes the file only, not the directory that holds it.
- Symlinked parent directories are followed.
- A hard link at the store path is not detected: a save truncates the file it shares.
- No record update or delete.
- Some code has no test:
  - `disk_manager.cpp`: the `EINTR` retry, the short-transfer continuation, a file that ends inside a
    page, the zero-byte `pwrite` guard, a failed `fstat`, `fcntl` flag change, `pread` or sync, and
    the `F_FULLFSYNC` fallback.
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
