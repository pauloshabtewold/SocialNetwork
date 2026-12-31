# tools/bench

Scripts and a query bench that produce the raw files under `docs/measurements/`.

## Invariants

- Scripts run `graphstore` commands on a store one at a time and reopen only after the previous
  process exited, or was killed and reaped, because `DurableStore::open` holds an exclusive
  `flock` on `<store>.lock`.

## Publishing a number

- Time a Release build in `build-release`, built with `-j2`, with no other build running.
  The Mac is shared, and the published notes say so.
- The programs print their arguments, machine and build info. Commit their stdout
  unedited and copy digits into the docs verbatim.
- `docs/measurements.md`, `docs/measurements-m9-m12.md` and the raw files they quote are
  the only home for measured numbers. The root README holds only the block that
  `tools/docs/readme_numbers.sh` generates from them, and links to both files.

## Decisions

- Every size is a required flag with no default, so each raw file's `args` line states the whole
  run. `--slow-queries` must not exceed `--queries` because distance runs over the first K of the
  Q pairs.
- `bench_suite.sh` calls the lookup, read-thread and harness recovery scripts unchanged,
  because locked smoke tests pin their output.
- `suggest` and `distance` are timed on the small dataset only. Both run a search per
  user, which makes them quadratic, and `src/graph` is locked.

## Layout for M8

- `tools/bench` holds the programs that use only the C++ standard library and the OS
  (`graphstore_graph_bench`, `graphstore_warm_lookup`, `graphstore_open_time`), their step
  scripts, `bench_suite.sh` (the m6 file names) and `m7_suite.sh` (file names from `--prefix`).
- `tools/lookup` and `tools/crash` are checksum-locked by
  `tests/bench_tools/locked_tools.cksum`; a new bench never goes there.
- `tools/baseline` holds `graphstore_baseline`, the unordered_map and database baseline, built
  only with `-DGRAPHSTORE_BASELINES=ON`; its library and build details are in
  `tools/baseline/README.md`, and nothing in this directory names that library:
  `M7_M003_S2` fails on that name in any file under `src/` or `tools/bench`.
- Raw files that the trace check of `docs/measurements.md` reads are flat under
  `docs/measurements/`; reruns whose numbers are not traced (`d6-rerun/`, `d9-rerun/`)
  sit in subdirectories.
- The M8 server bench is `graphstore_loadgen` with `m8_suite.sh` in `tools/server`, not here: it
  needs the socket client of `graphstore_server_core` and the socket include allow-list that only
  `tools/server` has. `m8_suite.sh` follows `m7_suite.sh` in its flags, refusals and step lines.
