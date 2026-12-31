# Measurements, milestones M9 to M12

The checks and loops of milestones M9 to M12 on the real programs. The rules of
[docs/measurements.md](measurements.md) hold here too: each raw file under `docs/measurements/`
is one run's stdout, committed unedited, and every number below is copied whole from the raw file
its section names, never rounded. They live in this file, not in `docs/measurements.md`, because
the milestone 8 trace check reads that file to its end against the milestone 8 raw files only;
`tests/docs_m9_m12/docs_test.cmake` traces every number here to a raw file named here instead.

The M10, M11 and M12 raw files record a Release build in their `info build_type=` lines;
`m9-hardening.txt` records no build lines. The build, from the repository root:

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

## Transactions (milestone 10)

Raw file: `docs/measurements/m10-kill9-txn.txt`, written by

```sh
sh tools/txn_crash/txn_kill9_loop.sh build-release build-release/m10k9 --rounds 100 --seed 20261229 --users 2000 --friendships 10000 --txn-users 50 --txn-friendships 20 > docs/measurements/m10-kill9-txn.txt
```

Each round starts `graphstore_txn_crash run` on the store the earlier rounds left, kills it with
`kill -9` after a seeded delay and verifies the store against every transaction the program
acknowledged. A transaction of 50 new users and 20 friendships is written as one group of log
records; `max_group_records` is the most records one acknowledged commit wrote. The `SUMMARY`
line of the raw file, copied whole:

```text
SUMMARY rounds=100 partial=0 lost=0 max_group_records=2
```

## Replication (milestone 11)

Raw files: `docs/measurements/m11-kill9-leader.txt` and `docs/measurements/m11-kill9-follower.txt`,
written by

```sh
sh tools/server/repl_kill9_loop.sh build-release build-release/m11k9-leader --kill leader --rounds 20 --seed 20261229 --writers 4 --users 2000 --friendships 10000 > docs/measurements/m11-kill9-leader.txt
sh tools/server/repl_kill9_loop.sh build-release build-release/m11k9-follower --kill follower --rounds 20 --seed 20261229 --writers 4 --users 2000 --friendships 10000 > docs/measurements/m11-kill9-follower.txt
```

In each round a leader and a follower start, a writer writes through the leader and the named
server is killed with `kill -9` after a seeded delay. Every round checks the leader store against
every acknowledged write so far (`missing`) and the follower store against the leader store, every
`user` and `friends` answer (`diverged`).

- `--kill follower`: the leader runs with `--checkpoint-records 1000000` (the
  `info leader_checkpoint_records` line), so it never checkpoints during a round and its log
  still holds every record the killed follower missed, however fast the machine writes. The
  follower is started again against the same, still running leader, the writer is stopped
  without a leader restart, and once the follower is level with that leader run
  the stores are compared. `snapshots` is the count of the restarted follower process: 0 means it
  caught up by streaming the records it missed, with no snapshot.
- `--kill leader`: odd rounds kill the leader under the running writer; even rounds stop the
  writer first and wait until the follower is level, then kill the leader. `follower_lsn` is the
  follower's `applied_lsn` once it has seen the leader go, `leader_lsn` the last LSN the leader
  kept, read from the leader started on the crashed store, and `not_in_leader` counts users, user
  lines and friend ids the follower store holds that the leader store lacks. A round fails when
  `follower_lsn` is above `leader_lsn`, when `not_in_leader` is not 0, or, in an even round, when
  the two LSNs differ. With equal LSNs the follower store is also compared line by line with the
  leader store (`check=full`); otherwise only `not_in_leader` runs (`check=containment`). The raw
  file shows `check=full` with equal LSNs in the 10 even rounds and `check=containment` with
  `follower_lsn` below `leader_lsn` in the 10 odd rounds. A new follower process then installs a
  snapshot of the restarted leader, and `snapshots` is its count.

The `SUMMARY` lines of the raw files, leader first, copied whole:

```text
SUMMARY rounds=20 missing=0 diverged=0 snapshots=20
```

```text
SUMMARY rounds=20 missing=0 diverged=0 snapshots=0
```

## Auth and TLS (milestone 12)

Raw file: `docs/measurements/m12-auth-tls.txt`, written from a Release build configured with
`-DGRAPHSTORE_TLS=ON` by

```sh
cmake -S . -B build-tls -G Ninja -DCMAKE_BUILD_TYPE=Release -DGRAPHSTORE_TLS=ON
cmake --build build-tls -j2
sh tools/server/m12_check.sh build-tls build-tls/m12meas > docs/measurements/m12-auth-tls.txt
```

The eight checks, each one `check` line ending `PASS` or `FAIL`: `plaintext_refused`,
`no_auth_first`, `wrong_token`, `right_token`, `tls_round_trip`, `bad_ca`,
`plaintext_client_vs_tls` and `token_not_logged`. The tokens are drawn from `/dev/urandom` for the
run and the certificates are made for it, and all of them are removed when it ends. The `SUMMARY`
line of the raw file, copied whole:

```text
SUMMARY checks=8 pass=8 fail=0
```
