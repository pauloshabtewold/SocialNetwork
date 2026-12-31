# tools/baseline

The opt-in baseline bench: `graphstore_baseline` answers the warm lookups of
`graphstore_warm_lookup` (`tools/bench/warm_lookup_bench.cpp`) with two other engines, so the milestone 7
numbers have a point of comparison.

## Invariants

- This directory is the only place SQLite appears. `tools/baseline/CMakeLists.txt`
  is added only when the build is configured with `-DGRAPHSTORE_BASELINES=ON`, and
  only `graphstore_baseline` links SQLite (`SQLite3::SQLite3`, or
  `SQLite::SQLite3` before CMake 4.1). Nothing under `src/` and no
  default target links it; the `M7_M003_S2` ctest fails when one does.
- SQLite comes from the platform: the macOS SDK (`sqlite3.h` and `libsqlite3` ship
  with Xcode's command line tools) or a system `libsqlite3` on Linux. A local
  macOS build installs nothing for it. In CI, the `baseline` job in
  `.github/workflows/baseline.yml` installs `libsqlite3-dev` on the runner and
  builds and runs the `M7_M003` tests.

## Build and run

```sh
cmake -S . -B build-baseline -G Ninja -DCMAKE_BUILD_TYPE=Release -DGRAPHSTORE_BASELINES=ON
cmake --build build-baseline -j2 --target graphstore_baseline
sh tools/baseline/baseline_time.sh build-baseline/tools/baseline/graphstore_baseline <workdir> <map|sqlite> <users> <friendships> <lookups> <seed>
```

`baseline_time.sh` prints the `args` line, the machine lines and the program's
`info` lines (the build lines of `tools/lookup/bench_data.h` plus
`info sqlite_version=`), then the program's output.

## Output lines

| line | engines | holds |
| ---- | ------- | ----- |
| `loaded engine=<e> users= friendships= friend_records=` | both | what was loaded |
| `load engine=<e> load_us=` | both | time from the first insert to the end of the load, for sqlite including the commit |
| `open engine=sqlite open_us=` | sqlite | reopen of the closed database through the first statement prepare |
| `pools engine=sqlite db_bytes= cache_kib=` | sqlite | database plus log size after the load, and the page cache set from it |
| `warm engine=<e> kind=<k> n= min_ns= median_ns= p99_ns= max_ns= total_ns= hash=` | both | each call timed alone |
| `batch engine=<e> kind=<k> n= total_ns= mean_ns=` | both | the whole loop timed once |

The sqlite `open` time covers `sqlite3_open_v2` and the prepare of the three
lookup statements, which read the schema and no data pages, so it is not
comparable to graphstore's open times, which read every record page and check the
index against the records.

The map engine prints no `open` or `pools` line: an in-memory map has no file to
reopen or cache. The hash of each kind equals `graphstore_warm_lookup`'s for the
same arguments, because both draw the same data and hash every answer the same way.

## Decisions

- SQLite runs in its durable mode, `journal_mode=WAL` with `synchronous=FULL`, and
  with `mmap_size=0`, so its reads go through its page cache as graphstore's go
  through its buffer pools.
- `friendships` is a `WITHOUT ROWID` table keyed by `(user, friend)` holding both
  directions, the layout of graphstore's friendships tree, and `friendsOf` reads it
  `ORDER BY friend`, so the answers are byte for byte graphstore's.
- The page cache is `(db_bytes + 1023) / 1024 + 1024` KiB, the file rounded up to
  KiB plus 1 MiB, the margin `graphstore_warm_lookup` gives its pools.
- Write latency per operation is not compared: the milestone 7 benches time loads,
  reopens and warm lookups only.
