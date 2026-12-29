# Measurements

These numbers come from one machine and one run each. Every value below is copied digit for digit
from the raw output in
`docs/measurements/m4-lookup-time.txt`, `docs/measurements/m4-kill9-loop.txt`,
`docs/measurements/m4-recovery-time.txt`, `docs/measurements/m3-recovery-time.txt` and
`docs/measurements/m3-kill9-loop.txt`, which hold the scripts' stdout unedited. The first three
were measured on milestone 4 code, the last two on milestone 3 code.

The milestone 5 sections use `docs/measurements/m5-read-threads.txt`,
`docs/measurements/m5-kill9-threads.txt` and `docs/measurements/m5-tsan-suite.txt`.

The milestone 6 sections at the end come from one run of the benchmark suite,
`tools/bench/bench_suite.sh`, on milestone 6 code. Its raw files are
`docs/measurements/m6-suite.txt`, `docs/measurements/m6-load.txt`,
`docs/measurements/m6-lookup-time.txt`, `docs/measurements/m6-read-threads.txt`,
`docs/measurements/m6-recovery-time.txt`, `docs/measurements/m6-recovery-large.txt`,
`docs/measurements/m6-graph-large.txt` and `docs/measurements/m6-graph-small.txt`, each a step's
stdout copied unedited. The summary table at the very end lists the headline values and the line
each one comes from.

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
`load_us=637044` for the load and `open_us=267748` for the reopen.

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
| findUser  | index | 750      | 20917     | 29458    | 61875     | 938        | 859         |
| findUser  | scan  | 7458     | 5416542   | 11205500 | 12297792  | 507758     | 0           |
| friendsOf | index | 833      | 98041     | 339584   | 1450125   | 0          | 1208        |
| friendsOf | scan  | 57599459 | 61301542  | 72629708 | 195351208 | 4927000    | 0           |
| isFriend  | index | 583      | 99041     | 334083   | 812167    | 0          | 1164        |
| isFriend  | scan  | 63500    | 57670208  | 69822292 | 138241292 | 3616399    | 0           |

Total time of the 1000 lookups, in nanoseconds (`total_ns`):

| kind      | index    | scan        |
| --------- | -------- | ----------- |
| findUser  | 19481456 | 5525046366  |
| friendsOf | 86817366 | 61713083377 |
| isFriend  | 86840615 | 44180557419 |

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
SUMMARY rounds=100 confirmed=7040 inflight_rounds=99 applied=82 absent=17 recovery_us_min=1974 recovery_us_median=32561 recovery_us_max=83617
```

In 99 of the 100 rounds a change was in flight at the kill; recovery found it applied in 82 and
absent in 17.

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
| 1      | 8882           | 1191559     |
| 2      | 8898           | 1202895     |
| 3      | 8892           | 1185005     |
| 4      | 8844           | 1204827     |
| 5      | 8912           | 1203765     |

Min 1185005, median 1202895, max 1204827 microseconds.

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

## Machine and build, milestone 5

The machine lines come from `docs/measurements/m5-read-threads.txt` (`uname -srm`,
`sysctl -n hw.model machdep.cpu.brand_string hw.memsize hw.ncpu hw.perflevel0.physicalcpu
hw.perflevel1.physicalcpu` and `sw_vers -productVersion`):

- Darwin 23.2.0 arm64, model Mac14,7, Apple M2, hw.memsize 8589934592 bytes, macOS 14.2.1
- 8 CPUs: 4 performance cores and 4 efficiency cores
- compiler Apple LLVM 15.0.0 (clang-1500.3.9.4), build type Release, no sanitizers, NDEBUG set

`docs/measurements/m5-kill9-threads.txt` records the arguments and the same build info, not the
machine; that run was on the same Mac.

Release build for the two measurements, from the repository root:

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j2 --target graphstore_read_threads graphstore_crash
```

The ThreadSanitizer run uses its own Debug build, which `tools/ci/tsan_suite.sh` makes with:

```sh
cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DGRAPHSTORE_SANITIZE=thread
cmake --build build-tsan -j2
```

The Mac was shared with other work during the measurements.

## Read speed with 1, 2, 4 and 8 threads

Command:

```sh
sh tools/lookup/read_threads_time.sh build-release/tools/lookup/graphstore_read_threads build-release/m5meas/rt 100000 500000 30000 20261225
```

Raw output: `docs/measurements/m5-read-threads.txt`.

The store held 100000 users and 500000 friendships (`friend_records=1000000`) on 5967 data pages
and 4429 index pages.

Method: one mix of 30000 lookups drawn with seed 20261225, in turn `findUser`, `friendsOf` and
`isFriend`, all through the index. For each thread count T the program reopens the store with the
default page pools, gives lookup i to thread i mod T and starts the threads together. All threads
share that one store. `wall_ns` runs from the start signal to the last join. `lookups_per_sec` is
the lookup count divided by `wall_ns` expressed in seconds. A `scale` line's `permille` is that
thread count's `lookups_per_sec` in thousandths of the one-thread value. The median is the sorted
per-lookup time at index (n - 1) / 2, over all threads, and p99 is the nearest-rank 99th
percentile. Integer division throughout. The OS file cache is warm from the load, so a pool read
need not reach the drive.

| threads | wall_ns   | lookups_per_sec | min_ns | median_ns | p99_ns | max_ns  | data_reads | index_reads |
| ------- | --------- | --------------- | ------ | --------- | ------ | ------- | ---------- | ----------- |
| 1       | 495089333 | 60595           | 541    | 20500     | 29459  | 73333   | 9421       | 36072       |
| 2       | 299664542 | 100111          | 708    | 22666     | 48875  | 1229000 | 9412       | 36005       |
| 4       | 149810250 | 200253          | 708    | 23500     | 41500  | 297458  | 9429       | 36204       |
| 8       | 212425708 | 141225          | 875    | 44375     | 187750 | 455791  | 9380       | 36294       |

```
scale threads=2 permille=1652
scale threads=4 permille=3304
scale threads=8 permille=2330
agree equal=1
```

`agree equal=1` means the order-free sum of per-lookup answer hashes was the same for every thread
count.

Read speed rose up to 4 threads. With 8 threads it was lower than with 4: 141225 against 200253
lookups per second, with median 44375 ns against 23500 and p99 187750 ns against 41500. The
machine has 4 performance and 4 efficiency cores, so 8 threads run on both kinds, and it was
shared with other work. This single run does not show which of those, or what contention inside
the engine, causes the drop.

## kill -9 loop with several writer threads, milestone 5

Command:

```sh
sh tools/crash/kill9_threads_loop.sh build-release/tools/crash/graphstore_crash build-release/m5meas/k9 100 20261225 64 4 4
```

Raw output: `docs/measurements/m5-kill9-threads.txt`.

Method: 100 rounds with seed 20261225, `checkpointRecords` 64, 4 writer threads and 4 reader
threads on one `DurableNetwork`, all rounds sharing one store. Each round kills the process with
`kill -9` at a seeded random moment, reopens the store and checks that every confirmed change of
every writer is present, that each attempt in flight is wholly applied or wholly absent, and that
the index matches the records. Each writer has its own log of attempts and confirmations, so one
round can have several attempts in flight. Every round line ends with `index=ok index_rebuilt=0`.
The SUMMARY line:

```
SUMMARY rounds=100 writers=4 readers=4 confirmed=7927 inflight_attempts=397 applied=83 absent=314 recovery_us_min=4437 recovery_us_median=32958 recovery_us_max=54843
```

Of 397 attempts in flight, 83 were found applied and 314 absent. The store runs one write at a
time, so at a kill the other writers are waiting for the `DurableNetwork` latch and their attempts have not
started.

## ThreadSanitizer suite, milestone 5

Command:

```sh
sh tools/ci/tsan_suite.sh build-tsan
```

Raw output: `docs/measurements/m5-tsan-suite.txt`.

Method: the script builds the Debug ThreadSanitizer tree, runs ctest there with `halt_on_error=1`
and counts ThreadSanitizer warnings in ctest's `LastTest.log` (in the build directory's Testing folder), which holds the output of
every test, passing ones included. It skips one section of that log, the `tsan_canary` test, whose
seeded data race is expected. It leaves one test out of the run: the milestone 5
`measurementsRawFiles` docs check, which reads this raw file while the run is still writing it.
That check still runs in the normal Debug and ASan suite and in CI.

From the raw output:

```
args build-tsan
Darwin 23.2.0 arm64
info compiler=Apple LLVM 15.0.0 (clang-1500.3.9.4)
info build_type=Debug
info sanitizers=thread
info ndebug=no
100% tests passed out of 255
Total Test time (real) = 1984.89 sec
tsan_warnings=0
```

All 255 tests run under ThreadSanitizer passed, and the warning count was 0.

## Machine and build, milestone 6

The machine lines come from `docs/measurements/m6-read-threads.txt` (`uname -srm`,
`sysctl -n hw.model machdep.cpu.brand_string hw.memsize hw.ncpu hw.perflevel0.physicalcpu
hw.perflevel1.physicalcpu` and `sw_vers -productVersion`). The other m6 step files that print
machine lines hold the same ones, except that `docs/measurements/m6-lookup-time.txt` and
`docs/measurements/m6-recovery-time.txt` print no `hw.ncpu` or `hw.perflevel` lines. The build lines are the program info lines. From the raw output:

```
Darwin 23.2.0 arm64
Mac14,7
Apple M2
8589934592
8
4
4
14.2.1
info compiler=Apple LLVM 15.0.0 (clang-1500.3.9.4)
info build_type=Release
info sanitizers=none
info ndebug=yes
```

Release build, from the repository root, with `-j2`:

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j2 --target graphstore graphstore_graph_bench graphstore_lookup graphstore_read_threads graphstore_crash
```

No build and no other measurement ran during the suite run; `ps` was checked for ninja, cmake,
clang and c++ first. The Mac is shared with other work, so other programs may have run.

## Benchmark suite, milestone 6

Command, from the repository root:

```sh
sh tools/bench/bench_suite.sh build-release build-release/m6meas build-release/m6out --users 100000 --friendships 500000 --lookups 1000 --thread-lookups 30000 --seed 20261225 --recovery-ops 4096 --recovery-repeats 5 --small-users 2000 --small-friendships 10000 --queries 100 --slow-queries 10
```

Raw output: `docs/measurements/m6-suite.txt`, the args line and one `step <name> exit=<code>` line
per step. The steps run in this order, each on its own fresh store in its own directory under
`build-release/m6meas`, and each writes its stdout to its own file:

| step | script | raw file |
| ---- | ------ | -------- |
| load | `tools/bench/cli_load_time.sh` | `docs/measurements/m6-load.txt` |
| lookup-time | `tools/lookup/lookup_time.sh` | `docs/measurements/m6-lookup-time.txt` |
| read-threads | `tools/lookup/read_threads_time.sh` | `docs/measurements/m6-read-threads.txt` |
| recovery-time | `tools/crash/recovery_time.sh` | `docs/measurements/m6-recovery-time.txt` |
| recovery-large | `tools/bench/cli_recovery_time.sh` | `docs/measurements/m6-recovery-large.txt` |
| graph-large | `tools/bench/graph_time.sh`, slow queries 0 | `docs/measurements/m6-graph-large.txt` |
| graph-small | `tools/bench/graph_time.sh` | `docs/measurements/m6-graph-small.txt` |

The load, lookup-time, read-threads, recovery-large and graph-large steps generate the same users
and friendships from seed 20261225; graph-small uses that seed on its smaller sizes, and
recovery-time uses the harness's own seed per repeat. The OS file cache is warm
from each step's own load, since dropping it needs root. Medians are the lower middle value and p99
the nearest-rank percentile, both in integer arithmetic, as in the sections above.

From the raw output:

```
step load exit=0
step lookup-time exit=0
step read-threads exit=0
step recovery-time exit=0
step recovery-large exit=0
step graph-large exit=0
step graph-small exit=0
```

## Load, milestone 6

Raw output: `docs/measurements/m6-load.txt`.

`graphstore generate` wrote the users file and `graphstore load` read it with `Network::readUsers`
and stored it with one `DurableNetwork::replaceWith`. The load line: users 100000, friendships
500000, friend records 1000000, `read_us=264617` for reading the file and `store_us=850017` for
writing the store. A fresh `graphstore stats` reopened it in `open_us=385067` on 5967 data pages
and 4429 index pages, and `graphstore verify` printed `verify index=ok`.

## Lookup time, milestone 6

Raw output: `docs/measurements/m6-lookup-time.txt`.

Method: as in the milestone 4 lookup time section, on this run's store. Times are nanoseconds per
lookup; `total_ns` is the sum over the lookups of the line.

| kind | path | min_ns | median_ns | p99_ns | max_ns | total_ns | data_reads | index_reads |
| ---- | ---- | ------ | --------- | ------ | ------ | -------- | ---------- | ----------- |
| findUser | index | 875 | 23083 | 35417 | 92709 | 21468335 | 938 | 859 |
| findUser | scan | 7375 | 5438167 | 11242292 | 14609916 | 5514079039 | 507758 | 0 |
| friendsOf | index | 958 | 101125 | 557542 | 1945375 | 95253566 | 0 | 1208 |
| friendsOf | scan | 57105458 | 57496208 | 65484375 | 73230292 | 58097752424 | 4927000 | 0 |
| isFriend | index | 583 | 100708 | 273000 | 797792 | 82964331 | 0 | 1164 |
| isFriend | scan | 57625 | 57232292 | 66039708 | 78298708 | 42769544331 | 3616399 | 0 |

```
agree kind=findUser equal=1
agree kind=friendsOf equal=1
agree kind=isFriend equal=1
```

## Read speed with 1, 2, 4 and 8 threads, milestone 6

Raw output: `docs/measurements/m6-read-threads.txt`.

Method: as in the milestone 5 read speed section, on this run's store.

| threads | wall_ns | lookups_per_sec | min_ns | median_ns | p99_ns | max_ns | data_reads | index_reads |
| ------- | ------- | --------------- | ------ | --------- | ------ | ------ | ---------- | ----------- |
| 1 | 490739959 | 61132 | 500 | 20541 | 29166 | 118041 | 9421 | 36072 |
| 2 | 268608166 | 111686 | 708 | 22416 | 30166 | 95334 | 9419 | 36035 |
| 4 | 147154792 | 203866 | 708 | 23458 | 35750 | 473208 | 9402 | 36197 |
| 8 | 211662125 | 141735 | 833 | 44292 | 186792 | 483625 | 9384 | 36269 |

```
scale threads=2 permille=1826
scale threads=4 permille=3334
scale threads=8 permille=2318
agree equal=1
```

## Recovery time, milestone 6

Harness store, raw output: `docs/measurements/m6-recovery-time.txt`. Method: as in the milestone 4
recovery time section. The harness store is small, so this measures the length of the log more
than the size of the store.

| repeat | wal_records | images_applied | pages_repaired | recovery_us |
| ------ | ----------- | -------------- | -------------- | ----------- |
| 1 | 4096 | 8882 | 0 | 1211429 |
| 2 | 4096 | 8898 | 0 | 1211216 |
| 3 | 4096 | 8892 | 0 | 1258703 |
| 4 | 4096 | 8844 | 0 | 1210779 |
| 5 | 4096 | 8912 | 0 | 1190843 |

Loaded store, raw output: `docs/measurements/m6-recovery-large.txt`. Method:
`tools/bench/cli_recovery_time.sh` generates and loads the same store as the load step, starts a
`graphstore shell` on it and feeds it changes that alternate adding a user and adding a
friendship. Once the shell has printed an `added` line for every change, so each one is confirmed,
the script kills it with `kill -9` and checks that the shell died of that signal. `graphstore stats` then reopens
the store, which replays the log, and `graphstore verify` checks the index. No checkpoint runs in
the shell, so the reopen replays every confirmed change.

The recovery line:

```
recovery confirmed=4096 users=102048 expected_users=102048 friend_records=1004096 expected_friend_records=1004096 index=ok
```

The reopen after the kill, the last `open` line: `open_us=1414615`, `records_replayed=4096` and
`images_applied=8069`. `open_us` is the whole `DurableNetwork::open` of the `stats` process: log replay, index check and loading the
`Network`.

## Graph query time, milestone 6

Large set, raw output: `docs/measurements/m6-graph-large.txt`; small set, raw output:
`docs/measurements/m6-graph-small.txt`. Each call is timed on its own; times are nanoseconds per
call.

The timer covers only the query call and the store of its answer. The hash of the answers, which
the `hash=` field prints, is computed after the clock stops, so these times do not include it.

`suggestFriends` and `distanceUser` run `shortestPath` to every user, so one call costs one
breadth-first search per user. They are timed on the small set only; the large set runs
`shortestPath` and `groups`, whose cost grows with the size of the graph.

Large set:

| kind | n | min_ns | median_ns | p99_ns | max_ns | total_ns |
| ---- | - | ------ | --------- | ------ | ------ | -------- |
| path | 100 | 31583 | 6052708 | 12174708 | 13080541 | 630380297 |
| groups | 100 | 10841667 | 12541667 | 18639375 | 19012416 | 1288673455 |

Small set:

| kind | n | min_ns | median_ns | p99_ns | max_ns | total_ns |
| ---- | - | ------ | --------- | ------ | ------ | -------- |
| path | 100 | 2459 | 103041 | 169334 | 174167 | 9970418 |
| groups | 100 | 138250 | 143500 | 165791 | 171542 | 14648332 |
| suggest | 10 | 138087541 | 140519834 | 143818250 | 143818250 | 1409374999 |
| distance | 10 | 180334 | 1400667 | 3327459 | 3327459 | 16424835 |

## Summary, milestone 6

Each value is the text after `<key>=` on the named line of the named raw file under
`docs/measurements/`, copied digit for digit.

| measurement | value | raw file | line | key |
| ----------- | ----- | -------- | ---- | --- |
| users loaded | 100000 | `m6-load.txt` | `load file=` | `users` |
| friendships loaded | 500000 | `m6-load.txt` | `load file=` | `friendships` |
| friend records stored | 1000000 | `m6-load.txt` | `load file=` | `friend_records` |
| users file read time, microseconds | 264617 | `m6-load.txt` | `load file=` | `read_us` |
| store write time, microseconds | 850017 | `m6-load.txt` | `load file=` | `store_us` |
| reopen of the loaded store, microseconds | 385067 | `m6-load.txt` | `open open_us=` | `open_us` |
| findUser median with index, nanoseconds | 23083 | `m6-lookup-time.txt` | `lookup kind=findUser path=index ` | `median_ns` |
| findUser median without index (scan), nanoseconds | 5438167 | `m6-lookup-time.txt` | `lookup kind=findUser path=scan ` | `median_ns` |
| friendsOf median with index, nanoseconds | 101125 | `m6-lookup-time.txt` | `lookup kind=friendsOf path=index ` | `median_ns` |
| friendsOf median without index (scan), nanoseconds | 57496208 | `m6-lookup-time.txt` | `lookup kind=friendsOf path=scan ` | `median_ns` |
| isFriend median with index, nanoseconds | 100708 | `m6-lookup-time.txt` | `lookup kind=isFriend path=index ` | `median_ns` |
| isFriend median without index (scan), nanoseconds | 57232292 | `m6-lookup-time.txt` | `lookup kind=isFriend path=scan ` | `median_ns` |
| read speed with 1 thread, lookups per second | 61132 | `m6-read-threads.txt` | `read threads=1 ` | `lookups_per_sec` |
| read speed with 2 threads, lookups per second | 111686 | `m6-read-threads.txt` | `read threads=2 ` | `lookups_per_sec` |
| read speed with 4 threads, lookups per second | 203866 | `m6-read-threads.txt` | `read threads=4 ` | `lookups_per_sec` |
| read speed with 8 threads, lookups per second | 141735 | `m6-read-threads.txt` | `read threads=8 ` | `lookups_per_sec` |
| harness recovery after kill -9, repeat 1, microseconds | 1211429 | `m6-recovery-time.txt` | `repeat 1 verify ` | `recovery_us` |
| harness recovery after kill -9, repeat 2, microseconds | 1211216 | `m6-recovery-time.txt` | `repeat 2 verify ` | `recovery_us` |
| harness recovery after kill -9, repeat 3, microseconds | 1258703 | `m6-recovery-time.txt` | `repeat 3 verify ` | `recovery_us` |
| harness recovery after kill -9, repeat 4, microseconds | 1210779 | `m6-recovery-time.txt` | `repeat 4 verify ` | `recovery_us` |
| harness recovery after kill -9, repeat 5, microseconds | 1190843 | `m6-recovery-time.txt` | `repeat 5 verify ` | `recovery_us` |
| loaded-store recovery after kill -9, changes confirmed | 4096 | `m6-recovery-large.txt` | `recovery confirmed=` | `confirmed` |
| loaded-store recovery reopen, microseconds | 1414615 | `m6-recovery-large.txt` | `open open_us=` | `open_us` |
| loaded-store recovery, log records replayed | 4096 | `m6-recovery-large.txt` | `open open_us=` | `records_replayed` |
| shortest path median, large set, nanoseconds | 6052708 | `m6-graph-large.txt` | `query kind=path ` | `median_ns` |
| groups median, large set, nanoseconds | 12541667 | `m6-graph-large.txt` | `query kind=groups ` | `median_ns` |
| shortest path median, small set, nanoseconds | 103041 | `m6-graph-small.txt` | `query kind=path ` | `median_ns` |
| groups median, small set, nanoseconds | 143500 | `m6-graph-small.txt` | `query kind=groups ` | `median_ns` |
| suggestions median, small set, nanoseconds | 140519834 | `m6-graph-small.txt` | `query kind=suggest ` | `median_ns` |
| distance median, small set, nanoseconds | 1400667 | `m6-graph-small.txt` | `query kind=distance ` | `median_ns` |

## Rerun after the missing store path change

The same suite, rerun with the arguments of the milestone 6 run but its own work and output
directories, on the commit `cli: load refuses a store whose data file is lost before it opens
anything (D9 review)` (branch `graphstore/d9-missing-store`; its short hash is left out because
every number in this file must trace to a raw file), where only `load` creates a
store, `shell` and every other command refuse a missing store path, and `load` on a new path reads
its users file before it opens the store. The milestone 6 sections
above and their raw files are unchanged; this rerun shows the suite still runs to completion on the
changed `graphstore` program.

Command, from the repository root:

```sh
sh tools/bench/bench_suite.sh build-release build-release/d9meas4 build-release/d9out4 --users 100000 --friendships 500000 --lookups 1000 --thread-lookups 30000 --seed 20261225 --recovery-ops 4096 --recovery-repeats 5 --small-users 2000 --small-friendships 10000 --queries 100 --slow-queries 10
```

Raw output, copied unedited from `build-release/d9out4` into `docs/measurements/d9-rerun/`:
`m6-suite.txt`, `m6-load.txt`, `m6-lookup-time.txt`, `m6-read-threads.txt`, `m6-recovery-time.txt`,
`m6-recovery-large.txt`, `m6-graph-large.txt` and `m6-graph-small.txt`. The file names are the ones
`bench_suite.sh` writes.

From `docs/measurements/d9-rerun/m6-suite.txt`:

```
step load exit=0
step lookup-time exit=0
step read-threads exit=0
step recovery-time exit=0
step recovery-large exit=0
step graph-large exit=0
step graph-small exit=0
```

## kill -9 loops rerun, D6

Build: the Release build of branch `graphstore/d6-refactor-rows-1-4` at the commit titled
`tests: D6 crash tool input and I/O checks, stat guard and index height`, which holds the D6
changes to the crash harness, the stat guards, the index height check and the saved errno values.

Commands, each with stdout and stderr captured to one file:

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build-release -j2
sh tools/crash/kill9_loop.sh build-release/tools/crash/graphstore_crash build-release/d6meas/k9 100 20261225 64
sh tools/crash/kill9_threads_loop.sh build-release/tools/crash/graphstore_crash build-release/d6meas/k9t 100 20261225 64 4 4
```

Raw output, committed unedited: `docs/measurements/d6-rerun/kill9_loop.txt` and
`docs/measurements/d6-rerun/kill9_threads_loop.txt`. Both scripts exited 0, every round line
reads `round <n>/100` with a verify line and no `MISMATCH`, and the last line of each file is its
SUMMARY line. The counts are not repeated here: the trace check of this document reads only raw
files directly under `docs/measurements/`, so the SUMMARY lines are read in the raw files.
