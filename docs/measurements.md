# Measurements

These numbers come from one machine and one run each. They are not a benchmark; benchmarks are
milestone 6. Every value below is copied digit for digit from the raw output in
`docs/measurements/m4-lookup-time.txt`, `docs/measurements/m4-kill9-loop.txt`,
`docs/measurements/m4-recovery-time.txt`, `docs/measurements/m3-recovery-time.txt` and
`docs/measurements/m3-kill9-loop.txt`, which hold the scripts' stdout unedited. The first three
were measured on milestone 4 code, the last two on milestone 3 code.

## Machine and build, milestone 4

The machine lines come from `docs/measurements/m4-lookup-time.txt` and
`docs/measurements/m4-recovery-time.txt` (`uname -srm`,
`sysctl -n hw.model machdep.cpu.brand_string hw.memsize` and `sw_vers -productVersion`), which
agree. `docs/measurements/m4-kill9-loop.txt` records only the arguments and build info; that run
was on the same machine and build in the same session. The build line comes from the program info
lines in all three:

- Darwin 23.2.0 arm64, model Mac14,7, Apple M2, hw.memsize 8589934592 bytes, macOS 14.2.1
- compiler Apple LLVM 15.0.0 (clang-1500.3.9.4), build type Release, no sanitizers, NDEBUG set

Build, from the repository root:

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j2 --target graphstore_lookup graphstore_crash
```

The machine is shared with another project's builds, so other work may have run during the
measurements.

## Lookup time

Command:

```sh
sh tools/lookup/lookup_time.sh build-release/tools/lookup/graphstore_lookup build-release/m4meas/lk 100000 500000 1000 20261225
```

Raw output: `docs/measurements/m4-lookup-time.txt`.

The store held 100000 users and 500000 friendships, stored as 1000000 directed friendship
records (`friend_records=1000000`), on 5967 data pages and 4429 index pages. One `replaceAll`
loaded it. The `load` line, printed on its own line after the `loaded` line, gives
`load_us=809860` for the load and `open_us=294301` for the reopen.

Method: `graphstore_lookup` draws one id sample with seed 20261225 and times 1000 lookups of each
kind (`findUser`, `friendsOf`, `isFriend`) through each path: `index` descends the B+ tree,
`scan` reads the record pages. Each path runs on a freshly reopened store. Open reads every
record page through the data buffer pool, so a run starts with the data pool holding the last
record pages of that scan and the index pool holding the index pages open read; the pools are not
empty. The OS file cache is warm from the load, since dropping it needs root, so a pool read need
not reach the drive. Each lookup line gives the pool disk reads of its run (`data_reads`,
`index_reads`) beside the times. The median is the lower middle value and p99 the value at index
ceil(99n/100)-1 of the sorted times. Times are nanoseconds per lookup.

| kind      | path  | min_ns   | median_ns | p99_ns   | max_ns    | data_reads | index_reads |
| --------- | ----- | -------- | --------- | -------- | --------- | ---------- | ----------- |
| findUser  | index | 750      | 20792     | 25000    | 186209    | 938        | 859         |
| findUser  | scan  | 7458     | 5403834   | 11095000 | 13075167  | 507758     | 0           |
| friendsOf | index | 875      | 116875    | 398250   | 1040584   | 0          | 1208        |
| friendsOf | scan  | 57156584 | 57415375  | 66569667 | 191067708 | 4927000    | 0           |
| isFriend  | index | 583      | 116250    | 484833   | 1019875   | 0          | 1164        |
| isFriend  | scan  | 57625    | 57219708  | 64905834 | 71077834  | 3616399    | 0           |

Total time of the 1000 lookups, in nanoseconds (`total_ns`):

| kind      | index    | scan        |
| --------- | -------- | ----------- |
| findUser  | 19285614 | 5502474136  |
| friendsOf | 93840928 | 58120424400 |
| isFriend  | 93612913 | 42619863874 |

Both paths gave the same answers for every kind: the answer hashes match on each pair of lines
and the three `agree` lines read `equal=1`.

## kill -9 loop, milestone 4

Command:

```sh
sh tools/crash/kill9_loop.sh build-release/tools/crash/graphstore_crash build-release/m4meas/k9 100 20261225 64
```

Raw output: `docs/measurements/m4-kill9-loop.txt`.

Method: as in the milestone 3 loop below, 100 rounds with seed 20261225 and `checkpointRecords`
64, all sharing one store. After the state check, verify in this build also compares the index
with the recovered records key by key (`verifyIndex`). Every round verified and every round line ends with `index=ok index_rebuilt=0`, so no
round needed an index rebuild. The SUMMARY line:

```
SUMMARY rounds=100 confirmed=7248 inflight_rounds=97 applied=87 absent=10 recovery_us_min=2380 recovery_us_median=32955 recovery_us_max=55481
```

In 97 of the 100 rounds a change was in flight at the kill; recovery found it applied in 87 and
absent in 10.

## Recovery time, milestone 4

Command:

```sh
sh tools/crash/recovery_time.sh build-release/tools/crash/graphstore_crash build-release/m4meas/rt 4096 5
```

Raw output: `docs/measurements/m4-recovery-time.txt`.

Method: as in the milestone 3 recovery time section below. Verify times the whole
`DurableNetwork::open`, which on this build also matches the index to the records; the key by key
`verifyIndex` check runs after the timed open. Every repeat verified all 4096
confirmed changes, replayed `wal_records=4096`, repaired no pages and ended with `index=ok
index_rebuilt=0`. `recovery_us` per repeat:

| repeat | images_applied | recovery_us |
| ------ | -------------- | ----------- |
| 1      | 8882           | 1192210     |
| 2      | 8898           | 1178141     |
| 3      | 8892           | 1188058     |
| 4      | 8844           | 1186202     |
| 5      | 8912           | 1200753     |

Min 1178141, median 1188058, max 1200753 microseconds.

## Machine and build, milestone 3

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

## Recovery time, milestone 3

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

## kill -9 loop, milestone 3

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
