# Measurements

These numbers come from one machine and one run each. They are not a benchmark; benchmarks are
milestone 6. Every value below is copied digit for digit from the raw output in
`docs/measurements/m3-recovery-time.txt` and `docs/measurements/m3-kill9-loop.txt`, which hold
the scripts' stdout unedited.

## Machine and build

The machine line comes only from `docs/measurements/m3-recovery-time.txt` (`uname -srm`,
`sysctl -n hw.model machdep.cpu.brand_string hw.memsize` and `sw_vers -productVersion`).
`docs/measurements/m3-kill9-loop.txt` records only the arguments and build info; that run was on
the same machine in the same session. The build line comes from the harness info lines in both:

- Darwin 23.2.0 arm64, model Mac14,7, Apple M2, hw.memsize 8589934592 bytes, macOS 14.2.1
- compiler Apple LLVM 15.0.0 (clang-1500.3.9.4), build type Release, no sanitizers, NDEBUG set

Build, from the repository root:

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j2 --target graphstore_crash
```

## Recovery time

Command:

```sh
sh tools/crash/recovery_time.sh build-release/tools/crash/graphstore_crash "$(mktemp -d)/rt" 4096 5
```

Raw output: `docs/measurements/m3-recovery-time.txt`.

Method: in each repeat the harness writer makes 4096 confirmed changes, holds, and is killed with
`kill -9`; verify then times the whole `DurableNetwork::open` (file opens, log replay, log reset,
index build and `Network` load) in microseconds. The script sets `--checkpoint-records` one above
the change count, so no checkpoint runs and the log reaches 4096 records, the longest log a default
store (`checkpointRecords` 4096) replays. The times hold for this harness's op mix: replay cost also
grows with the store size and depends on the page images per record, and these runs applied 8844
to 8912 images each.

Every repeat verified all 4096 confirmed changes, replayed `wal_records=4096` and repaired no
pages. `recovery_us` per repeat:

| repeat | images_applied | recovery_us |
| ------ | -------------- | ----------- |
| 1      | 8882           | 605189      |
| 2      | 8898           | 616727      |
| 3      | 8892           | 575141      |
| 4      | 8844           | 577539      |
| 5      | 8912           | 581674      |

Min 575141, median 581674, max 616727 microseconds.

## kill -9 loop

Command:

```sh
sh tools/crash/kill9_loop.sh build-release/tools/crash/graphstore_crash "$(mktemp -d)/k9" 100 20261225 64
```

Raw output: `docs/measurements/m3-kill9-loop.txt`.

Method: 100 rounds with seed 20261225 and `checkpointRecords` 64. Each round kills the writer
with `kill -9` at a seeded random moment, reopens the store and checks that every confirmed
change is present. The change in flight at the kill may be present or absent. All rounds share
one store, which grows, so `confirmed` is cumulative. Verify compares exact state and also fails
on unconfirmed changes.

Every round verified. The SUMMARY line:

```
SUMMARY rounds=100 confirmed=7793 inflight_rounds=100 applied=92 absent=8 recovery_us_min=8380 recovery_us_median=21206 recovery_us_max=109106
```

In 100 rounds a change was in flight at the kill; recovery found it applied in 92 and absent in
8. Recovery here replays a short log, since a checkpoint runs every 64 records, so its times are
far below the recovery time section.
