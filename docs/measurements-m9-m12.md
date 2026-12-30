# Measurements, milestones M9 to M12

The checks and loops of milestones M9 to M12 on the real programs. The rules of
[docs/measurements.md](measurements.md) hold here too: each raw file under `docs/measurements/`
is one run's stdout, committed unedited, and every number below is copied whole from the raw file
its section names, never rounded. They live in this file, not in `docs/measurements.md`, because
the milestone 8 trace check reads that file to its end against the milestone 8 raw files only;
`tests/docs_m9_m12/docs_test.cmake` traces every number here to a raw file named here instead.

Each run used a Release build, from the repository root:

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j2
```

## Hardening (milestone 9)

Raw file: `docs/measurements/m9-hardening.txt`, written by

```sh
sh tools/server/m9_check.sh build-release build-release/m9check > docs/measurements/m9-hardening.txt
```

The `graphstore_shell`, `graphstore_friends` and `graphstore_server` lines are the three programs
run on a path with no store: each exits 4 and `files=none` shows that nothing, not even a lock
file, was created there. Those three lines come from the CLI's existence check
(`checkStoreForOpen` in `tools/cli/commands.cpp`, which `graphstore_server` calls too), which
refuses the path before any file is opened; the store's own check under the lock, for a store
removed after that check, is covered by the `M9F_` tests in `tests/m9_followup/`. The `idle`
line is a `graphstore_server --idle-timeout 2 --max-connections 1` whose only slot an idle client holds: `closed_after_ms` is the time from the
start of that client until a second client was served, measured with `time -p` in hundredths of a second,
so it is the idle wait plus the client start and at most one retry of the second client.
`slot_reused=yes` says the freed slot served the next connection.
