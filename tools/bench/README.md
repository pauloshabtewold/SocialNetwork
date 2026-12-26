# tools/bench

Scripts and a query bench that produce the raw files under `docs/measurements/`.

## Publishing a number

- Time a Release build in `build-release`, built with `-j2`, with no other build running.
  The Mac is shared, and the published notes say so.
- The programs print their arguments, machine and build info. Commit their stdout
  unedited and copy digits into the docs verbatim.
- `docs/measurements.md` and the raw files it quotes are the only home for measured
  numbers. The root README links to them.

## Decisions

- `bench_suite.sh` calls the lookup, read-thread and harness recovery scripts unchanged,
  because locked smoke tests pin their output.
- `suggest` and `distance` are timed on the small dataset only. Both run a search per
  user, which makes them quadratic, and `src/graph` is locked.
