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

## Machine and build, milestone 7

The machine lines come from `docs/measurements/m7-after-read-threads.txt` (`uname -srm`,
`sysctl -n hw.model machdep.cpu.brand_string hw.memsize hw.ncpu hw.perflevel0.physicalcpu
hw.perflevel1.physicalcpu` and `sw_vers -productVersion`), and
`docs/measurements/m7-before-read-threads.txt` holds the same lines. As in milestone 6,
`docs/measurements/m7-after-lookup-time.txt` and `docs/measurements/m7-after-recovery-time.txt`
print no `hw.ncpu` or `hw.perflevel` lines. The build lines are the program info lines. From the
raw output:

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
cmake --build build-release -j2 --target graphstore graphstore_graph_bench graphstore_lookup graphstore_read_threads graphstore_crash graphstore_warm_lookup graphstore_open_time
```

Baseline build, from the repository root, with `-j2`, in its own build directory:

```sh
cmake -S . -B build-baseline -G Ninja -DCMAKE_BUILD_TYPE=Release -DGRAPHSTORE_BASELINES=ON
cmake --build build-baseline -j2 --target graphstore_baseline
```

Before each run `df` showed enough free space and `ps` showed no ninja, cmake, clang or c++
process. `sysctl vm.swapusage` was recorded before and after each run; those values are in the
run reports, not here, because every number in this file must trace to a raw file. The Mac is
shared with other work, so other programs may have run.

## Benchmark suite, milestone 7

Commands, from the repository root, the before run first:

```sh
sh tools/bench/m7_suite.sh build-release build-release/m7meas-before build-release/m7out-before --prefix m7-before --users 1000000 --friendships 5000000 --lookups 1000 --warm-lookups 100000 --thread-lookups 30000 --seed 20261225 --recovery-ops 4096 --recovery-repeats 5 --open-repeats 3 --crc-bytes 67108864 --small-users 2000 --small-friendships 10000 --queries 100 --slow-queries 10
sh tools/bench/m7_suite.sh build-release build-release/m7meas-after build-release/m7out-after --prefix m7-after --users 1000000 --friendships 5000000 --lookups 1000 --warm-lookups 100000 --thread-lookups 30000 --seed 20261225 --recovery-ops 4096 --recovery-repeats 5 --open-repeats 3 --crc-bytes 67108864 --small-users 2000 --small-friendships 10000 --queries 100 --slow-queries 10
```

The before run ran on the milestone 7 branch with the engine still unchanged; its raw files were
committed in the commit titled `bench: commit the m7 before raw files`. The after run ran with
the warm lookup and open fixes in place, with the same programs, flags and machine.
Raw output: `docs/measurements/m7-before-suite.txt` and `docs/measurements/m7-after-suite.txt`,
the args line and one `step <name> exit=<code>` line per step. The steps run in this order,
each on its own fresh store in its own directory, and each writes its stdout to its own file:

| step | script | before raw file | after raw file |
| ---- | ------ | --------------- | -------------- |
| load | `tools/bench/cli_load_time.sh` | `docs/measurements/m7-before-load.txt` | `docs/measurements/m7-after-load.txt` |
| lookup-time | `tools/lookup/lookup_time.sh` | `docs/measurements/m7-before-lookup-time.txt` | `docs/measurements/m7-after-lookup-time.txt` |
| read-threads | `tools/lookup/read_threads_time.sh` | `docs/measurements/m7-before-read-threads.txt` | `docs/measurements/m7-after-read-threads.txt` |
| recovery-time | `tools/crash/recovery_time.sh` | `docs/measurements/m7-before-recovery-time.txt` | `docs/measurements/m7-after-recovery-time.txt` |
| recovery-large | `tools/bench/cli_recovery_time.sh` | `docs/measurements/m7-before-recovery-large.txt` | `docs/measurements/m7-after-recovery-large.txt` |
| graph-large | `tools/bench/graph_time.sh`, slow queries 0 | `docs/measurements/m7-before-graph-large.txt` | `docs/measurements/m7-after-graph-large.txt` |
| graph-small | `tools/bench/graph_time.sh` | `docs/measurements/m7-before-graph-small.txt` | `docs/measurements/m7-after-graph-small.txt` |
| warm-lookup | `tools/bench/warm_lookup_time.sh` | `docs/measurements/m7-before-warm-lookup.txt` | `docs/measurements/m7-after-warm-lookup.txt` |
| open-time | `tools/bench/open_time.sh` | `docs/measurements/m7-before-open-time.txt` | `docs/measurements/m7-after-open-time.txt` |

The first seven steps are the milestone 6 steps with the same scripts, at the larger sizes of
the args line. The OS file cache is warm from each step's own load, since dropping it needs
root. Medians are the lower middle value and p99 the nearest-rank percentile, both in integer
arithmetic, as in the sections above. Both suite files read, after their args line:

```
step load exit=0
step lookup-time exit=0
step read-threads exit=0
step recovery-time exit=0
step recovery-large exit=0
step graph-large exit=0
step graph-small exit=0
step warm-lookup exit=0
step open-time exit=0
```

## Warm lookup time, milestone 7

Raw output: `docs/measurements/m7-before-warm-lookup.txt` and
`docs/measurements/m7-after-warm-lookup.txt`, from `tools/bench/warm_lookup_time.sh`.

Method: `graphstore_warm_lookup` loads the same users, friendships and sample of lookups as
`graphstore_lookup` for the same arguments, then reopens the store with data and index pools a
little larger than the files, as the `pools` line shows: the page counts of both files and the
frames of both pools. One untimed pass of all three kinds reads every page the run needs into
the pools. Then each kind is timed once per call and once as a whole batch, on the index path
and on one thread. A `warm` line holds the per-call times in nanoseconds, the disk reads of both
pools over the timed loop and the hash of every answer; a `batch` line the whole loop and its
mean; the `timer` line the cost of an empty timed region, the floor under every per-call value.

Before:

```
loaded users=1000000 friendships=5000000 friend_records=10000000 data_pages=59876 index_pages=44248 index_rebuilt=0
load load_us=9503817 open_us=4160897
pools data_pages=59876 index_pages=44248 data_frames=60132 index_frames=44504
warm engine=graphstore kind=findUser n=100000 min_ns=708 median_ns=1291 p99_ns=6500 max_ns=12023125 total_ns=164883030 data_reads=0 index_reads=0 hash=6028883747591019843
batch engine=graphstore kind=findUser n=100000 total_ns=119530417 mean_ns=1195
warm engine=graphstore kind=friendsOf n=100000 min_ns=667 median_ns=1333 p99_ns=2833 max_ns=14167 total_ns=147661113 data_reads=0 index_reads=0 hash=9575987881127102947
batch engine=graphstore kind=friendsOf n=100000 total_ns=147877958 mean_ns=1478
warm engine=graphstore kind=isFriend n=100000 min_ns=666 median_ns=1667 p99_ns=2334 max_ns=7708 total_ns=163421169 data_reads=0 index_reads=0 hash=18178914836283676420
batch engine=graphstore kind=isFriend n=100000 total_ns=181793542 mean_ns=1817
timer n=100000 median_ns=0 p99_ns=42
```

After:

```
loaded users=1000000 friendships=5000000 friend_records=10000000 data_pages=59876 index_pages=44248 index_rebuilt=0
load load_us=8882523 open_us=2691719
pools data_pages=59876 index_pages=44248 data_frames=60132 index_frames=44504
warm engine=graphstore kind=findUser n=100000 min_ns=291 median_ns=708 p99_ns=1209 max_ns=14041 total_ns=72026675 data_reads=0 index_reads=0 hash=6028883747591019843
batch engine=graphstore kind=findUser n=100000 total_ns=63984917 mean_ns=639
warm engine=graphstore kind=friendsOf n=100000 min_ns=333 median_ns=792 p99_ns=1208 max_ns=7125 total_ns=80918997 data_reads=0 index_reads=0 hash=9575987881127102947
batch engine=graphstore kind=friendsOf n=100000 total_ns=77292459 mean_ns=772
warm engine=graphstore kind=isFriend n=100000 min_ns=208 median_ns=667 p99_ns=1000 max_ns=9000 total_ns=67801191 data_reads=0 index_reads=0 hash=18178914836283676420
batch engine=graphstore kind=isFriend n=100000 total_ns=65329125 mean_ns=653
timer n=100000 median_ns=0 p99_ns=42
```

`data_reads=0 index_reads=0` on every warm line shows the pools held every page, so these times
measure the lookup code and not the disk. The hash of each kind is the same in both files, so
both runs gave the same answers.

## Open and recovery time, milestone 7

Raw output: `docs/measurements/m7-before-open-time.txt` and
`docs/measurements/m7-after-open-time.txt`, from `tools/bench/open_time.sh`.

Method: `graphstore_open_time` loads the store, closes it, and times each open, followed by a
close outside the timed region:

- `store-clean`: `DurableStore::open` of the closed store
- `network-clean`: `DurableNetwork::open` of the closed store, which also builds the in-memory
  graph
- `store-wal`: `DurableStore::open` of a copy of a store left with logged changes to replay, the
  changes `tools/bench/cli_recovery_time.sh` sends, written by a handle dropped without close
- `network-wal`: `DurableNetwork::open` of such a copy

Each kind ends with a summary line holding the lower-middle median. The `crc32` line times
`crc32()` over a buffer of seeded random bytes and prints its throughput in bytes per second.
The whole open is timed end to end; the engine has no phase timers.

Before:

```
open kind=store-clean repeat=1 open_us=3420082
open kind=store-clean repeat=2 open_us=3485127
open kind=store-clean repeat=3 open_us=3355110
open kind=store-clean summary median_us=3420082
open kind=network-clean repeat=1 open_us=4997352
open kind=network-clean repeat=2 open_us=4914179
open kind=network-clean repeat=3 open_us=4868323
open kind=network-clean summary median_us=4914179
open kind=store-wal repeat=1 open_us=5292921 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=store-wal repeat=2 open_us=4766115 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=store-wal repeat=3 open_us=5580216 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=store-wal summary median_us=5292921
open kind=network-wal repeat=1 open_us=6752181 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=network-wal repeat=2 open_us=6605171 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=network-wal repeat=3 open_us=8254783 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=network-wal summary median_us=6752181
crc32 bytes=67108864 repeats=3 min_ns=154455792 median_ns=155422292 max_ns=155448709 bytes_per_sec=431784032 value=2495530983
```

After:

```
open kind=store-clean repeat=1 open_us=1887391
open kind=store-clean repeat=2 open_us=1914627
open kind=store-clean repeat=3 open_us=2428328
open kind=store-clean summary median_us=1914627
open kind=network-clean repeat=1 open_us=2086547
open kind=network-clean repeat=2 open_us=2098799
open kind=network-clean repeat=3 open_us=2014906
open kind=network-clean summary median_us=2086547
open kind=store-wal repeat=1 open_us=2845977 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=store-wal repeat=2 open_us=2826500 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=store-wal repeat=3 open_us=3045709 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=store-wal summary median_us=2845977
open kind=network-wal repeat=1 open_us=3199992 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=network-wal repeat=2 open_us=3234964 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=network-wal repeat=3 open_us=3092897 records_scanned=4096 images_applied=8161 images_skipped=52 index_images_applied=8270 index_rebuilt=0
open kind=network-wal summary median_us=3199992
crc32 bytes=67108864 repeats=3 min_ns=40295500 median_ns=40347667 max_ns=40388917 bytes_per_sec=1663265040 value=2495530983
```

Loaded store after `kill -9` of a `graphstore shell`, raw output:
`docs/measurements/m7-before-recovery-large.txt` and `docs/measurements/m7-after-recovery-large.txt`.
Method: as in the milestone 6 recovery time section. The reopen after the kill, before and
after:

```
open open_us=6391837 records_replayed=4096 images_applied=8161 pages_repaired=0 torn_bytes_cut=0 index_rebuilt=0
open open_us=2632057 records_replayed=4096 images_applied=8161 pages_repaired=0 torn_bytes_cut=0 index_rebuilt=0
```

Harness store, raw output: `docs/measurements/m7-before-recovery-time.txt` and
`docs/measurements/m7-after-recovery-time.txt`. Method: as in the milestone 4 recovery time
section. Before:

```
repeat 1 verify confirmed=4096 inflight=none resolved=none users=1210 friendships=1266 wal_records=4096 images_applied=8882 pages_repaired=0 torn_bytes_cut=0 recovery_us=1189927 index=ok index_rebuilt=0
repeat 2 verify confirmed=4096 inflight=none resolved=none users=1215 friendships=1199 wal_records=4096 images_applied=8898 pages_repaired=0 torn_bytes_cut=0 recovery_us=1246102 index=ok index_rebuilt=0
repeat 3 verify confirmed=4096 inflight=none resolved=none users=1267 friendships=1163 wal_records=4096 images_applied=8892 pages_repaired=0 torn_bytes_cut=0 recovery_us=1206312 index=ok index_rebuilt=0
repeat 4 verify confirmed=4096 inflight=none resolved=none users=1223 friendships=1279 wal_records=4096 images_applied=8844 pages_repaired=0 torn_bytes_cut=0 recovery_us=1228956 index=ok index_rebuilt=0
repeat 5 verify confirmed=4096 inflight=none resolved=none users=1198 friendships=1258 wal_records=4096 images_applied=8912 pages_repaired=0 torn_bytes_cut=0 recovery_us=1213794 index=ok index_rebuilt=0
```

After:

```
repeat 1 verify confirmed=4096 inflight=none resolved=none users=1210 friendships=1266 wal_records=4096 images_applied=8882 pages_repaired=0 torn_bytes_cut=0 recovery_us=333018 index=ok index_rebuilt=0
repeat 2 verify confirmed=4096 inflight=none resolved=none users=1215 friendships=1199 wal_records=4096 images_applied=8898 pages_repaired=0 torn_bytes_cut=0 recovery_us=336170 index=ok index_rebuilt=0
repeat 3 verify confirmed=4096 inflight=none resolved=none users=1267 friendships=1163 wal_records=4096 images_applied=8892 pages_repaired=0 torn_bytes_cut=0 recovery_us=417617 index=ok index_rebuilt=0
repeat 4 verify confirmed=4096 inflight=none resolved=none users=1223 friendships=1279 wal_records=4096 images_applied=8844 pages_repaired=0 torn_bytes_cut=0 recovery_us=345411 index=ok index_rebuilt=0
repeat 5 verify confirmed=4096 inflight=none resolved=none users=1198 friendships=1258 wal_records=4096 images_applied=8912 pages_repaired=0 torn_bytes_cut=0 recovery_us=388834 index=ok index_rebuilt=0
```

## Baselines, milestone 7

Raw output: `docs/measurements/m7-baseline-map.txt` and `docs/measurements/m7-baseline-sqlite.txt`,
from `tools/baseline/baseline_time.sh` on the baseline build above.

Method: `graphstore_baseline` in `tools/baseline`, built only with `-DGRAPHSTORE_BASELINES=ON`,
loads the same users and friendships and answers the same warm lookups as
`graphstore_warm_lookup` with two other engines. The map engine keeps everything in a
`std::unordered_map`; it has no file to reopen or cache, so it prints no `open` or `pools` line.
The SQLite engine runs in WAL mode with `synchronous=FULL` and memory mapping off, with a page
cache sized from the database file and its log, as the `pools` line shows; its `open` line is the reopen of
the closed database. That reopen times `sqlite3_open_v2` and the prepare of the three lookup
statements, which read the schema and no data pages, so it is not comparable to graphstore's open
rows, which read every record page and check the index against the records. `tools/baseline/README.md` holds the schema and settings. Write latency per
operation is not compared.

Map engine:

```
info sqlite_version=3.43.2
loaded engine=map users=1000000 friendships=5000000 friend_records=10000000
load engine=map load_us=295374
warm engine=map kind=findUser n=100000 min_ns=0 median_ns=250 p99_ns=417 max_ns=3667 total_ns=24020750 hash=6028883747591019843
batch engine=map kind=findUser n=100000 total_ns=18101792 mean_ns=181
warm engine=map kind=friendsOf n=100000 min_ns=0 median_ns=333 p99_ns=542 max_ns=12542 total_ns=32514706 hash=9575987881127102947
batch engine=map kind=friendsOf n=100000 total_ns=29839833 mean_ns=298
warm engine=map kind=isFriend n=100000 min_ns=0 median_ns=125 p99_ns=458 max_ns=3250 total_ns=15706830 hash=18178914836283676420
batch engine=map kind=isFriend n=100000 total_ns=7947292 mean_ns=79
```

SQLite engine:

```
info sqlite_version=3.43.2
loaded engine=sqlite users=1000000 friendships=5000000 friend_records=10000000
load engine=sqlite load_us=6800393
open engine=sqlite open_us=1612
pools engine=sqlite db_bytes=163528704 cache_kib=160720
warm engine=sqlite kind=findUser n=100000 min_ns=2667 median_ns=3375 p99_ns=7167 max_ns=87792 total_ns=356972609 hash=6028883747591019843
batch engine=sqlite kind=findUser n=100000 total_ns=334530292 mean_ns=3345
warm engine=sqlite kind=friendsOf n=100000 min_ns=1667 median_ns=2875 p99_ns=5500 max_ns=133916 total_ns=312059741 hash=9575987881127102947
batch engine=sqlite kind=friendsOf n=100000 total_ns=287473542 mean_ns=2874
warm engine=sqlite kind=isFriend n=100000 min_ns=1208 median_ns=2500 p99_ns=3875 max_ns=114375 total_ns=252719443 hash=18178914836283676420
batch engine=sqlite kind=isFriend n=100000 total_ns=248893125 mean_ns=2488
```

The warm hash of each kind equals graphstore's in `docs/measurements/m7-after-warm-lookup.txt`, so
every engine gave the same answers.

## Cold lookups, read speed, load and graph queries, milestone 7

These are the milestone 6 steps at the sizes of the args line above. Methods are as in the
milestone 6 sections.

Load, raw output: `docs/measurements/m7-before-load.txt` and `docs/measurements/m7-after-load.txt`.
The load line holds the time to read the users file and to write the store; the open line the
reopen of the loaded store by a fresh `graphstore stats`. Before, then after:

```
load file=build-release/m7meas-before/load/users.txt users=1000000 friendships=5000000 friend_records=10000000 read_us=2763417 store_us=8725286
open open_us=5395428 records_replayed=0 images_applied=0 pages_repaired=0 torn_bytes_cut=0 index_rebuilt=0
load file=build-release/m7meas-after/load/users.txt users=1000000 friendships=5000000 friend_records=10000000 read_us=2765573 store_us=6685483
open open_us=1881182 records_replayed=0 images_applied=0 pages_repaired=0 torn_bytes_cut=0 index_rebuilt=0
```

Cold lookup time with and without the index, raw output:
`docs/measurements/m7-before-lookup-time.txt` and `docs/measurements/m7-after-lookup-time.txt`.
Before:

```
lookup kind=findUser path=index n=1000 min_ns=3167 median_ns=290791 p99_ns=31119041 max_ns=53965416 total_ns=1082328436 data_reads=996 index_reads=1079 hash=18294596519955999764
lookup kind=findUser path=scan n=1000 min_ns=88833 median_ns=61742792 p99_ns=119180584 max_ns=142474375 total_ns=59752633324 data_reads=5435250 index_reads=0 hash=18294596519955999764
lookup kind=friendsOf path=index n=1000 min_ns=13583 median_ns=281375 p99_ns=3033833 max_ns=10051666 total_ns=611333064 data_reads=0 index_reads=1924 hash=6293865794987627306
lookup kind=friendsOf path=scan n=1000 min_ns=573391166 median_ns=574852542 p99_ns=650628167 max_ns=698675875 total_ns=581117058920 data_reads=49262000 index_reads=0 hash=6293865794987627306
lookup kind=isFriend path=index n=1000 min_ns=3000 median_ns=261667 p99_ns=1792500 max_ns=2540125 total_ns=541245466 data_reads=0 index_reads=1870 hash=7055057276295054757
lookup kind=isFriend path=scan n=1000 min_ns=355084 median_ns=573437792 p99_ns=631791250 max_ns=656331167 total_ns=433298652911 data_reads=36784318 index_reads=0 hash=7055057276295054757
agree kind=findUser equal=1
agree kind=friendsOf equal=1
agree kind=isFriend equal=1
```

After:

```
lookup kind=findUser path=index n=1000 min_ns=416 median_ns=152208 p99_ns=249791 max_ns=1923792 total_ns=117181255 data_reads=996 index_reads=1079 hash=18294596519955999764
lookup kind=findUser path=scan n=1000 min_ns=31333 median_ns=21433875 p99_ns=41704542 max_ns=49475333 total_ns=20819219916 data_reads=5435250 index_reads=0 hash=18294596519955999764
lookup kind=friendsOf path=index n=1000 min_ns=4125 median_ns=169958 p99_ns=376750 max_ns=1168000 total_ns=171395415 data_reads=0 index_reads=1924 hash=6293865794987627306
lookup kind=friendsOf path=scan n=1000 min_ns=229541833 median_ns=235576833 p99_ns=275334917 max_ns=300805500 total_ns=238354387055 data_reads=49262000 index_reads=0 hash=6293865794987627306
lookup kind=isFriend path=index n=1000 min_ns=458 median_ns=170792 p99_ns=384458 max_ns=1250042 total_ns=171815149 data_reads=0 index_reads=1870 hash=7055057276295054757
lookup kind=isFriend path=scan n=1000 min_ns=138083 median_ns=234456000 p99_ns=263179583 max_ns=291578583 total_ns=177460106830 data_reads=36784318 index_reads=0 hash=7055057276295054757
agree kind=findUser equal=1
agree kind=friendsOf equal=1
agree kind=isFriend equal=1
```

Read speed with 1, 2, 4 and 8 threads, raw output:
`docs/measurements/m7-before-read-threads.txt` and `docs/measurements/m7-after-read-threads.txt`.
Before:

```
read threads=1 lookups=30000 wall_ns=2395861583 lookups_per_sec=12521 min_ns=667 median_ns=28833 p99_ns=230291 max_ns=3012917 data_reads=9943 index_reads=54341 hash=17466661826796043392
read threads=2 lookups=30000 wall_ns=575986208 lookups_per_sec=52084 min_ns=709 median_ns=22833 p99_ns=199917 max_ns=612250 data_reads=9943 index_reads=54376 hash=17466661826796043392
read threads=4 lookups=30000 wall_ns=304486500 lookups_per_sec=98526 min_ns=792 median_ns=24291 p99_ns=205084 max_ns=729458 data_reads=9940 index_reads=54474 hash=17466661826796043392
read threads=8 lookups=30000 wall_ns=248327584 lookups_per_sec=120808 min_ns=1083 median_ns=47167 p99_ns=229625 max_ns=933458 data_reads=9931 index_reads=54504 hash=17466661826796043392
scale threads=2 permille=4159
scale threads=4 permille=7868
scale threads=8 permille=9648
agree equal=1
```

After:

```
read threads=1 lookups=30000 wall_ns=1843662625 lookups_per_sec=16271 min_ns=334 median_ns=10916 p99_ns=193333 max_ns=8407958 data_reads=9943 index_reads=54341 hash=17466661826796043392
read threads=2 lookups=30000 wall_ns=173158666 lookups_per_sec=173251 min_ns=375 median_ns=7708 p99_ns=149791 max_ns=966000 data_reads=9941 index_reads=54249 hash=17466661826796043392
read threads=4 lookups=30000 wall_ns=228581834 lookups_per_sec=131244 min_ns=458 median_ns=10083 p99_ns=208250 max_ns=706875 data_reads=9937 index_reads=54532 hash=17466661826796043392
read threads=8 lookups=30000 wall_ns=167929625 lookups_per_sec=178646 min_ns=583 median_ns=30958 p99_ns=173666 max_ns=4657958 data_reads=9944 index_reads=54461 hash=17466661826796043392
scale threads=2 permille=10647
scale threads=4 permille=8066
scale threads=8 permille=10979
agree equal=1
```

The threads=1 row runs first after the load. Each row opens a fresh store and makes about the
same disk reads, as the data_reads and index_reads fields show, so the extra wall time of the
threads=1 row is a first-run cost outside the pools, and the scale line for threads=2 is not a
scaling claim.

Graph query time, raw output: `docs/measurements/m7-before-graph-large.txt`,
`docs/measurements/m7-after-graph-large.txt`, `docs/measurements/m7-before-graph-small.txt` and
`docs/measurements/m7-after-graph-small.txt`. Times are nanoseconds per call.
Large set, before, then after:

```
query kind=path n=100 min_ns=423208 median_ns=123679667 p99_ns=198781125 max_ns=199315583 total_ns=11582738373 hash=18121045783906948948
query kind=groups n=100 min_ns=205237208 median_ns=209926292 p99_ns=243237792 max_ns=243792208 total_ns=21329673962 hash=11915814428745462437
query kind=path n=100 min_ns=433375 median_ns=121691333 p99_ns=229658625 max_ns=232100708 total_ns=11623486832 hash=18121045783906948948
query kind=groups n=100 min_ns=200628167 median_ns=208376542 p99_ns=257570291 max_ns=258932875 total_ns=21464837253 hash=11915814428745462437
```

Small set, before, then after:

```
query kind=path n=100 min_ns=2208 median_ns=86917 p99_ns=146875 max_ns=151584 total_ns=8523126 hash=9951546726462574102
query kind=groups n=100 min_ns=96416 median_ns=107750 p99_ns=131041 max_ns=135834 total_ns=10810875 hash=2505483734364653893
query kind=suggest n=10 min_ns=84515250 median_ns=84951167 p99_ns=85431000 max_ns=85431000 total_ns=849612040 hash=8100457598859795030
query kind=distance n=10 min_ns=123042 median_ns=887542 p99_ns=2098292 max_ns=2098292 total_ns=10455751 hash=1248422372378036213
query kind=path n=100 min_ns=2208 median_ns=78000 p99_ns=126916 max_ns=127958 total_ns=7557121 hash=9951546726462574102
query kind=groups n=100 min_ns=93375 median_ns=101833 p99_ns=126709 max_ns=127792 total_ns=10316212 hash=2505483734364653893
query kind=suggest n=10 min_ns=84360958 median_ns=85745583 p99_ns=95730958 max_ns=95730958 total_ns=880203543 hash=8100457598859795030
query kind=distance n=10 min_ns=135667 median_ns=979750 p99_ns=2318375 max_ns=2318375 total_ns=11584790 hash=1248422372378036213
```

## Summary, milestone 7

Each value is the text after `<key>=` on the named line of the named raw file under
`docs/measurements/`, copied digit for digit.

| measurement | value | raw file | line | key |
| ----------- | ----- | -------- | ---- | --- |
| users loaded | 1000000 | `m7-after-load.txt` | `load file=` | `users` |
| friendships loaded | 5000000 | `m7-after-load.txt` | `load file=` | `friendships` |
| warm findUser median, before, nanoseconds | 1291 | `m7-before-warm-lookup.txt` | `warm engine=graphstore kind=findUser ` | `median_ns` |
| warm findUser nearest-rank tail, before, nanoseconds | 6500 | `m7-before-warm-lookup.txt` | `warm engine=graphstore kind=findUser ` | `p99_ns` |
| warm friendsOf median, before, nanoseconds | 1333 | `m7-before-warm-lookup.txt` | `warm engine=graphstore kind=friendsOf ` | `median_ns` |
| warm friendsOf nearest-rank tail, before, nanoseconds | 2833 | `m7-before-warm-lookup.txt` | `warm engine=graphstore kind=friendsOf ` | `p99_ns` |
| warm isFriend median, before, nanoseconds | 1667 | `m7-before-warm-lookup.txt` | `warm engine=graphstore kind=isFriend ` | `median_ns` |
| warm isFriend nearest-rank tail, before, nanoseconds | 2334 | `m7-before-warm-lookup.txt` | `warm engine=graphstore kind=isFriend ` | `p99_ns` |
| warm findUser median, after, nanoseconds | 708 | `m7-after-warm-lookup.txt` | `warm engine=graphstore kind=findUser ` | `median_ns` |
| warm findUser nearest-rank tail, after, nanoseconds | 1209 | `m7-after-warm-lookup.txt` | `warm engine=graphstore kind=findUser ` | `p99_ns` |
| warm friendsOf median, after, nanoseconds | 792 | `m7-after-warm-lookup.txt` | `warm engine=graphstore kind=friendsOf ` | `median_ns` |
| warm friendsOf nearest-rank tail, after, nanoseconds | 1208 | `m7-after-warm-lookup.txt` | `warm engine=graphstore kind=friendsOf ` | `p99_ns` |
| warm isFriend median, after, nanoseconds | 667 | `m7-after-warm-lookup.txt` | `warm engine=graphstore kind=isFriend ` | `median_ns` |
| warm isFriend nearest-rank tail, after, nanoseconds | 1000 | `m7-after-warm-lookup.txt` | `warm engine=graphstore kind=isFriend ` | `p99_ns` |
| warm findUser median, unordered_map baseline, nanoseconds | 250 | `m7-baseline-map.txt` | `warm engine=map kind=findUser ` | `median_ns` |
| warm friendsOf median, unordered_map baseline, nanoseconds | 333 | `m7-baseline-map.txt` | `warm engine=map kind=friendsOf ` | `median_ns` |
| warm isFriend median, unordered_map baseline, nanoseconds | 125 | `m7-baseline-map.txt` | `warm engine=map kind=isFriend ` | `median_ns` |
| warm findUser median, SQLite baseline, nanoseconds | 3375 | `m7-baseline-sqlite.txt` | `warm engine=sqlite kind=findUser ` | `median_ns` |
| warm friendsOf median, SQLite baseline, nanoseconds | 2875 | `m7-baseline-sqlite.txt` | `warm engine=sqlite kind=friendsOf ` | `median_ns` |
| warm isFriend median, SQLite baseline, nanoseconds | 2500 | `m7-baseline-sqlite.txt` | `warm engine=sqlite kind=isFriend ` | `median_ns` |
| cold findUser median with index, after, nanoseconds | 152208 | `m7-after-lookup-time.txt` | `lookup kind=findUser path=index ` | `median_ns` |
| cold friendsOf median with index, after, nanoseconds | 169958 | `m7-after-lookup-time.txt` | `lookup kind=friendsOf path=index ` | `median_ns` |
| cold isFriend median with index, after, nanoseconds | 170792 | `m7-after-lookup-time.txt` | `lookup kind=isFriend path=index ` | `median_ns` |
| read speed with 1 thread, after, lookups per second | 16271 | `m7-after-read-threads.txt` | `read threads=1 ` | `lookups_per_sec` |
| read speed with 2 threads, after, lookups per second | 173251 | `m7-after-read-threads.txt` | `read threads=2 ` | `lookups_per_sec` |
| read speed with 4 threads, after, lookups per second | 131244 | `m7-after-read-threads.txt` | `read threads=4 ` | `lookups_per_sec` |
| read speed with 8 threads, after, lookups per second | 178646 | `m7-after-read-threads.txt` | `read threads=8 ` | `lookups_per_sec` |
| store-clean open median, before, microseconds | 3420082 | `m7-before-open-time.txt` | `open kind=store-clean summary ` | `median_us` |
| network-clean open median, before, microseconds | 4914179 | `m7-before-open-time.txt` | `open kind=network-clean summary ` | `median_us` |
| store-wal open median, before, microseconds | 5292921 | `m7-before-open-time.txt` | `open kind=store-wal summary ` | `median_us` |
| network-wal open median, before, microseconds | 6752181 | `m7-before-open-time.txt` | `open kind=network-wal summary ` | `median_us` |
| store-clean open median, after, microseconds | 1914627 | `m7-after-open-time.txt` | `open kind=store-clean summary ` | `median_us` |
| network-clean open median, after, microseconds | 2086547 | `m7-after-open-time.txt` | `open kind=network-clean summary ` | `median_us` |
| store-wal open median, after, microseconds | 2845977 | `m7-after-open-time.txt` | `open kind=store-wal summary ` | `median_us` |
| network-wal open median, after, microseconds | 3199992 | `m7-after-open-time.txt` | `open kind=network-wal summary ` | `median_us` |
| loaded-store recovery reopen, before, microseconds | 6391837 | `m7-before-recovery-large.txt` | `open open_us=` | `open_us` |
| loaded-store recovery reopen, after, microseconds | 2632057 | `m7-after-recovery-large.txt` | `open open_us=` | `open_us` |
| CRC throughput, before, bytes per second | 431784032 | `m7-before-open-time.txt` | `crc32 bytes=` | `bytes_per_sec` |
| CRC throughput, after, bytes per second | 1663265040 | `m7-after-open-time.txt` | `crc32 bytes=` | `bytes_per_sec` |
| graphstore load, microseconds | 8882523 | `m7-after-warm-lookup.txt` | `load load_us=` | `load_us` |
| unordered_map baseline load, microseconds | 295374 | `m7-baseline-map.txt` | `load engine=map ` | `load_us` |
| SQLite baseline load, microseconds | 6800393 | `m7-baseline-sqlite.txt` | `load engine=sqlite ` | `load_us` |
| SQLite baseline reopen, microseconds | 1612 | `m7-baseline-sqlite.txt` | `open engine=sqlite ` | `open_us` |

## Machine and build, milestone 8

The milestone 8 raw files are `docs/measurements/m8-suite.txt` (the suite's args line and the exit
code of each step), `docs/measurements/m8-server-load.txt` (the load runs) and
`docs/measurements/m8-kill9-net.txt` (the `kill -9` loop over the network), all written by one
Release build. The machine lines come from `docs/measurements/m8-server-load.txt` (`uname -srm`,
`sysctl -n hw.model machdep.cpu.brand_string hw.memsize hw.ncpu hw.perflevel0.physicalcpu
hw.perflevel1.physicalcpu` and `sw_vers -productVersion`), and the build lines are the
`graphstore_server` info lines. `docs/measurements/m8-kill9-net.txt` holds the same four info
lines and no machine lines. From the raw output:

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
cmake --build build-release -j2 --target graphstore graphstore_server graphstore_client graphstore_loadgen
```

The two runs, from the repository root with relative paths, the second after the first on the
same build:

```sh
sh tools/server/m8_suite.sh build-release build-release/m8meas build-release/m8out --users 100000 --friendships 500000 --seed 20261225 --requests 20000 --clients 1,2,4,8,16
sh tools/server/net_kill9_loop.sh build-release build-release/m8meas-k9 --rounds 100 --seed 20261225 --writers 4 --users 2000 --friendships 10000 > build-release/m8-kill9-net.txt
```

`m8-suite.txt` and `m8-server-load.txt` are copied unedited from `build-release/m8out`, and
`m8-kill9-net.txt` from `build-release`. Each run is a single run on one shared Mac, over the
loopback interface only. Free memory and free disk space were checked before the runs, with no
other build running, but those values are not quoted here, because every number in this file must
trace to a raw file. Other programs may have run.

## Server load, milestone 8

One store is generated by `graphstore generate` and loaded by `graphstore load`, and one
`graphstore_server` serves it for every run. `graphstore_loadgen run` first runs read mode for
each client count, on the store as generated, and then mixed mode for each client count. Read
mode alternates `friends <id>` and `user <id>` with ids drawn from the seed. Mixed mode makes
every tenth request of a client a write between that client's own new users (an `add-user`, or an
`add-friend` of its two newest unpaired users) and the rest reads. Each request is timed from
before the send to after the decoded response, in nanoseconds; the median is the lower middle
value and p99 the nearest-rank percentile, both in integer arithmetic. `rps` is the floor of the
requests times one million over `elapsed_us`, the wall time from the moment every client is ready
to the last client's end. The requests of a run are split evenly over its clients.

From `docs/measurements/m8-server-load.txt`, the load, listening, run, stopped, verify, stats and
open lines:

```
load file=build-release/m8meas/users.txt users=100000 friendships=500000 friend_records=1000000 read_us=266728 store_us=621114
listening host=127.0.0.1 port=56627 max_connections=64
run mode=read clients=1 requests=20000 errors=0 elapsed_us=1035456 rps=19315 min_ns=29584 median_ns=50250 p99_ns=108542 max_ns=1484584
run mode=read clients=2 requests=20000 errors=0 elapsed_us=604932 rps=33061 min_ns=32125 median_ns=59375 p99_ns=121666 max_ns=704834
run mode=read clients=4 requests=20000 errors=0 elapsed_us=309628 rps=64593 min_ns=32709 median_ns=55959 p99_ns=124750 max_ns=197667
run mode=read clients=8 requests=20000 errors=0 elapsed_us=250686 rps=79781 min_ns=34292 median_ns=91625 p99_ns=181375 max_ns=277250
run mode=read clients=16 requests=20000 errors=0 elapsed_us=265609 rps=75298 min_ns=37000 median_ns=198583 p99_ns=444708 max_ns=1086917
run mode=mixed clients=1 requests=20000 errors=0 elapsed_us=8986266 rps=2225 min_ns=30833 median_ns=206042 p99_ns=4056708 max_ns=30371958
run mode=mixed clients=2 requests=20000 errors=0 elapsed_us=7993224 rps=2502 min_ns=71333 median_ns=217667 p99_ns=4611917 max_ns=11938166
run mode=mixed clients=4 requests=20000 errors=0 elapsed_us=7385757 rps=2707 min_ns=77333 median_ns=281666 p99_ns=7856625 max_ns=18211292
run mode=mixed clients=8 requests=20000 errors=0 elapsed_us=7193274 rps=2780 min_ns=129625 median_ns=799458 p99_ns=11935458 max_ns=29424625
run mode=mixed clients=16 requests=20000 errors=0 elapsed_us=7061427 rps=2832 min_ns=191709 median_ns=4624000 p99_ns=19923084 max_ns=35044958
stopped connections=72 requests=200010
verify index=ok
stats users=106684 friend_records=1006632 data_pages=6105 index_pages=4502
open open_us=158141 records_replayed=0 images_applied=0 pages_repaired=0 torn_bytes_cut=0 index_rebuilt=0
```

Read runs, copied digit for digit from the `run mode=read` lines:

| clients | rps | median_ns | p99_ns |
| ------- | --- | --------- | ------ |
| 1 | 19315 | 50250 | 108542 |
| 2 | 33061 | 59375 | 121666 |
| 4 | 64593 | 55959 | 124750 |
| 8 | 79781 | 91625 | 181375 |
| 16 | 75298 | 198583 | 444708 |

Mixed runs, copied digit for digit from the `run mode=mixed` lines:

| clients | rps | median_ns | p99_ns |
| ------- | --- | --------- | ------ |
| 1 | 2225 | 206042 | 4056708 |
| 2 | 2502 | 217667 | 4611917 |
| 4 | 2707 | 281666 | 7856625 |
| 8 | 2780 | 799458 | 11935458 |
| 16 | 2832 | 4624000 | 19923084 |

## kill -9 loop over the network, milestone 8

`tools/server/net_kill9_loop.sh` starts `graphstore_server` on the store in each round, starts
`graphstore_loadgen writer` with its writer connections, and kills the server with `kill -9`
after a seeded delay. Each writer adds a user while it has fewer than two unpaired users of its
own, else befriends its two newest, and appends a line to its ack log only after it decoded a
code 0 response, which the server sends only after the store synced the change. The loop gives
the writer a different seed in each round, but `--seed` does not change what the writer writes:
every user name holds the writer connection and a counter (`k9 w<i> n<k>`), so rounds repeat
names. After the kill, `tools/server/net_kill9_verify.sh` opens the store with the `graphstore`
CLI, not the server, and checks every acknowledged user with its name, every acknowledged
friendship, and the index, over the ack logs of every round so far. So a user lost in round r
fails round r before a later round can reuse its id. A round also fails when the writer reports a
refused write or exits with a status other than 0. The round lines count over every round so far.

From `docs/measurements/m8-kill9-net.txt`, the load line, the first and last round lines and the
SUMMARY line:

```
load file=build-release/m8meas-k9/users.txt users=2000 friendships=10000 friend_records=20000 read_us=5107 store_us=33903
round 1/100 delay=0.447s writers=4 acked_users=85 acked_friendships=40 missing=0 users=2086 index=ok
round 100/100 delay=0.433s writers=4 acked_users=10167 acked_friendships=4883 missing=0 users=12232 index=ok
SUMMARY rounds=100 writers=4 acked_users=10167 acked_friendships=4883 missing=0
```

## Summary, milestone 8

Each value is the text after `<key>=` on the named line of the named raw file under
`docs/measurements/`, copied digit for digit.

| measurement | value | raw file | line | key |
| ----------- | ----- | -------- | ---- | --- |
| users loaded | 100000 | `m8-server-load.txt` | `load file=` | `users` |
| friendships loaded | 500000 | `m8-server-load.txt` | `load file=` | `friendships` |
| read run, 1 client, requests per second | 19315 | `m8-server-load.txt` | `run mode=read clients=1 ` | `rps` |
| read run, 1 client, median latency, nanoseconds | 50250 | `m8-server-load.txt` | `run mode=read clients=1 ` | `median_ns` |
| read run, 1 client, nearest-rank tail latency, nanoseconds | 108542 | `m8-server-load.txt` | `run mode=read clients=1 ` | `p99_ns` |
| read run, 2 clients, requests per second | 33061 | `m8-server-load.txt` | `run mode=read clients=2 ` | `rps` |
| read run, 2 clients, median latency, nanoseconds | 59375 | `m8-server-load.txt` | `run mode=read clients=2 ` | `median_ns` |
| read run, 2 clients, nearest-rank tail latency, nanoseconds | 121666 | `m8-server-load.txt` | `run mode=read clients=2 ` | `p99_ns` |
| read run, 4 clients, requests per second | 64593 | `m8-server-load.txt` | `run mode=read clients=4 ` | `rps` |
| read run, 4 clients, median latency, nanoseconds | 55959 | `m8-server-load.txt` | `run mode=read clients=4 ` | `median_ns` |
| read run, 4 clients, nearest-rank tail latency, nanoseconds | 124750 | `m8-server-load.txt` | `run mode=read clients=4 ` | `p99_ns` |
| read run, 8 clients, requests per second | 79781 | `m8-server-load.txt` | `run mode=read clients=8 ` | `rps` |
| read run, 8 clients, median latency, nanoseconds | 91625 | `m8-server-load.txt` | `run mode=read clients=8 ` | `median_ns` |
| read run, 8 clients, nearest-rank tail latency, nanoseconds | 181375 | `m8-server-load.txt` | `run mode=read clients=8 ` | `p99_ns` |
| read run, 16 clients, requests per second | 75298 | `m8-server-load.txt` | `run mode=read clients=16 ` | `rps` |
| read run, 16 clients, median latency, nanoseconds | 198583 | `m8-server-load.txt` | `run mode=read clients=16 ` | `median_ns` |
| read run, 16 clients, nearest-rank tail latency, nanoseconds | 444708 | `m8-server-load.txt` | `run mode=read clients=16 ` | `p99_ns` |
| mixed run, 1 client, requests per second | 2225 | `m8-server-load.txt` | `run mode=mixed clients=1 ` | `rps` |
| mixed run, 1 client, median latency, nanoseconds | 206042 | `m8-server-load.txt` | `run mode=mixed clients=1 ` | `median_ns` |
| mixed run, 1 client, nearest-rank tail latency, nanoseconds | 4056708 | `m8-server-load.txt` | `run mode=mixed clients=1 ` | `p99_ns` |
| mixed run, 2 clients, requests per second | 2502 | `m8-server-load.txt` | `run mode=mixed clients=2 ` | `rps` |
| mixed run, 2 clients, median latency, nanoseconds | 217667 | `m8-server-load.txt` | `run mode=mixed clients=2 ` | `median_ns` |
| mixed run, 2 clients, nearest-rank tail latency, nanoseconds | 4611917 | `m8-server-load.txt` | `run mode=mixed clients=2 ` | `p99_ns` |
| mixed run, 4 clients, requests per second | 2707 | `m8-server-load.txt` | `run mode=mixed clients=4 ` | `rps` |
| mixed run, 4 clients, median latency, nanoseconds | 281666 | `m8-server-load.txt` | `run mode=mixed clients=4 ` | `median_ns` |
| mixed run, 4 clients, nearest-rank tail latency, nanoseconds | 7856625 | `m8-server-load.txt` | `run mode=mixed clients=4 ` | `p99_ns` |
| mixed run, 8 clients, requests per second | 2780 | `m8-server-load.txt` | `run mode=mixed clients=8 ` | `rps` |
| mixed run, 8 clients, median latency, nanoseconds | 799458 | `m8-server-load.txt` | `run mode=mixed clients=8 ` | `median_ns` |
| mixed run, 8 clients, nearest-rank tail latency, nanoseconds | 11935458 | `m8-server-load.txt` | `run mode=mixed clients=8 ` | `p99_ns` |
| mixed run, 16 clients, requests per second | 2832 | `m8-server-load.txt` | `run mode=mixed clients=16 ` | `rps` |
| mixed run, 16 clients, median latency, nanoseconds | 4624000 | `m8-server-load.txt` | `run mode=mixed clients=16 ` | `median_ns` |
| mixed run, 16 clients, nearest-rank tail latency, nanoseconds | 19923084 | `m8-server-load.txt` | `run mode=mixed clients=16 ` | `p99_ns` |
| kill -9 loop rounds | 100 | `m8-kill9-net.txt` | `SUMMARY rounds=` | `rounds` |
| kill -9 loop writer connections | 4 | `m8-kill9-net.txt` | `SUMMARY rounds=` | `writers` |
| kill -9 loop acknowledged users | 10167 | `m8-kill9-net.txt` | `SUMMARY rounds=` | `acked_users` |
| kill -9 loop acknowledged friendships | 4883 | `m8-kill9-net.txt` | `SUMMARY rounds=` | `acked_friendships` |
| kill -9 loop acknowledged changes missing | 0 | `m8-kill9-net.txt` | `SUMMARY rounds=` | `missing` |
