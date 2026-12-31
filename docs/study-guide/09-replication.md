# GraphStore study guide, part 9: replication

This guide covers milestone 11: a leader `graphstore_server` that ships its write-ahead log to
read-only followers over its own TCP protocol, the follower that applies it, and the `kill -9`
loops that check both sides. Each part says how the code works, why it was built that way, what
else was considered, likely interview questions with answers, and exercises to code yourself.
Read [part 7](07-server.md) and [part 8](08-transactions.md) first, and run the quickstart in the
README so a configured `build` directory exists. Tests you write go in files of your own under
`tests/m11_repl`, added to `m11_repl_tests` in `tests/m11_repl/CMakeLists.txt`; keep the `M11_`
prefix the file gives every test, because other ctests count tests by name patterns. Measured
results are in [docs/measurements-m9-m12.md](../measurements-m9-m12.md).

## Part 1: WAL shipping

### How it works here

A server started with `--leader` answers one more request, `repl-follow <epoch|-> <next-lsn>`.
The connection that sent it is handed to `streamToFollower` (`tools/server/replication.cpp`) and
from then on carries only code 0 response frames whose stdout is one binary message each. A
`Records` message holds whole closed groups of log records exactly as the leader wrote them,
CRC32 included, read by `WriteAheadLog::readShippable` from the follower's next LSN on.
`readShippable` stops at the last record that is both synced and closes a group, so a follower
never holds a record a leader crash could still cut.

The follower (`Follower` in the same file) appends each record with `WriteAheadLog::appendRaw`,
which checks the length, the image count, the CRC32, the flags, every image and that the LSN is
the follower log's next one, then syncs the log. `DurableStore::applyShipped` then runs the
recovery path every open runs: redo into the data file, a log reset, and a reopen of the pools and
the in-memory index, after which `DurableNetwork` rebuilds its `Network` from the rows.

The leader keeps no state per follower beyond the connection: the follower's next LSN is in the
request, and its log is the record of what it applied.

### Why this way

Shipping raw records means the follower verifies exactly the bytes the leader logged, and applies
page images instead of running commands again, so it cannot diverge on a validation that a
command re-run would decide differently. Response frames already carry arbitrary bytes, so the
protocol needed no new frame type. Reusing the recovery path for every batch costs a pass over the
whole store per batch, but that path is the one every open already tests and it is crash-safe at
each step; batches therefore take every group that is ready, up to `kReplBatchBytes`.

The leader's index pages are in the records too, but they describe the leader's index file.
`applyShipped` removes the follower's index before it appends anything and rebuilds it from the
records at the reopen, so an index image of the leader never lands in the follower's index.

### Alternatives considered

- Logical replication, sending the commands. Rejected: the brief names WAL shipping, and a
  command re-run on the follower can fail or decide differently.
- Installing shipped images straight into the follower's buffer pool. Rejected: it needs a second
  refresh path for the in-memory index and the `Network`, with no existing tests.
- A separate replication port and protocol. Rejected: GSP1 frames already carry the bytes, and one
  port keeps the connection cap and the stop logic in one place.

### Interview questions

1. **Why may a leader ship only closed groups?**
   A group that is not closed can still be cut by the leader's next open after a crash. A
   follower that held it would have a change the leader no longer has.
2. **What does the follower check before it appends a shipped record?**
   Its length and image count, its CRC32, its flags, the checksum and page id of every image, and
   that its LSN is the follower log's next LSN.
3. **Why does the follower rebuild its index instead of replaying the leader's index pages?**
   The leader's index pages belong to the leader's index file. The follower's index, rebuilt from
   its own records, can have other page ids, and mixing the two would corrupt it.
4. **What state does the leader keep per follower?**
   Only the open connection and the next LSN to send. A restarted follower says where it is.

### Exercises

1. **Goal:** add a `ReplLog` test that ships a three-record group with a byte cap smaller than one
   record and checks that the whole group still comes back.
   **Files:** a test file of your own in `tests/m11_repl`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M11_ReplLog' --output-on-failure`
   Done when every `ReplLog` test passes.
2. **Goal:** make `appendRaw` refuse a record whose first image is not the lowest page id of the
   record, and test it.
   **Files:** `src/storage/wal.cpp` and a test file of your own in `tests/m11_repl`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M11_' --output-on-failure`
   Done when every `M11_` test passes.

## Part 2: Catch-up and snapshots

### How it works here

Every leader run draws a random 64-bit epoch. A follower that installs a snapshot writes
`<store>.replica` with that epoch, by a temp file and a rename, and sends it in every later
`repl-follow`. The leader sends a snapshot instead of records when the follower sends `-`,
another epoch, or an LSN below the start of the leader's log, which a checkpoint resets.
A leader that checkpoints while a follower is down (by default after `checkpointRecords` log
records, `--checkpoint-records` on the server) is normal, and that follower's restart then costs
one snapshot instead of a short stream.

`DurableStore::snapshotData` reads every data page through the buffer pool under the store's
shared latch and records the log's next LSN; the leader streams the copy in `kReplChunkBytes`
chunks after the latch is released, and the last message carries the CRC32 of the whole copy.
The follower writes the chunks to `<store>.repl-snapshot`, checks the CRC32 and calls
`installSnapshot`: sync and check the file, checkpoint, remove the index and the log, rename the
snapshot over the data file, write a fresh log at the snapshot LSN and reopen with an index
rebuild.

A follower that loses its leader reconnects every `kReplReconnectMs`; one that hears nothing for
`kReplReadTimeoutMs`, five heartbeats, reconnects too. The connect and the greeting are bounded
by the same timeout and watch the wake pipe, so a leader that is stopped or hung after the TCP
handshake never holds the follower's stop. The role line shows `connected=yes` only once the
subscription has received the leader's first heartbeat or record batch, or installed its
snapshot, and the leader sends that first heartbeat at once.

A leader holds one snapshot copy at a time: a stream builds and sends a snapshot only while it
holds the leader's snapshot slot, and other streams that need one wait for it. The holder keeps
the slot for its whole transfer, however slowly its follower reads, and the waiters are not
queued: a waiting follower drops its silent subscription after `kReplReadTimeoutMs` and
resubscribes, and whichever stream finds the slot free next takes it.

`applyShipped` checks every record of a batch, its length, image count, CRC32, flags, images and
an LSN run that starts at the follower's next LSN, before it checkpoints or removes the index, so
a damaged batch leaves the store unchanged; it also walks the data page ids against the end of
the data file, as redo would, so a record naming a page past the end is refused the same way. An
apply or install that fails after the store began to change leaves the follower's graph handle
broken: the follower thread stops subscribing, the role line shows `broken=yes`, and every read
and `checkpoint` gets code 4 with the cause, which ends in `reopen the store`, until the server is
restarted; `role` still answers, and writes, `load` and `repl-follow` keep their code 2 refusals.
A failure before the store changed leaves the follower replicating.

### Why this way

No store format holds an identity, so a follower could otherwise stream records onto unrelated
pages. Within one leader run the store's flock keeps the leader's history linear, and nothing but
the follower thread writes a store that has `<store>.replica`: the CLI refuses its writes and
`load`, and a server without `--follow-host` refuses to start on it. So an equal epoch shows the
follower holds a prefix of that history, as long as nobody removes the marker and writes to the
store by hand. A leader restart forces one snapshot, which also
covers changes made to the leader store while no server ran.

Dirty pages live only in the pool until a checkpoint, so reading the data file directly would mix
versions; reading through the pool under the shared latch sees exactly the committed state.
Streaming after the latch is released keeps a slow follower from stalling the leader's writers.
Every crash point of the install leaves either the old or the new data file, and a missing log is
recreated at open after the largest page LSN, so the follower can subscribe again from there.

### Alternatives considered

- A store identity written into the data file. Rejected: a format change, and a restarted leader
  can still have changed offline, which the epoch covers by forcing a snapshot.
- Keeping the leader's log until every follower has read it. Rejected: one dead follower would
  stop the log from ever being reset.
- Shipping the index file with the snapshot. Rejected: the follower rebuilds its index after
  every batch anyway, so the copy would be thrown away.

### Interview questions

1. **When does a follower get a snapshot instead of records?**
   When it has no replica marker, its marker names another epoch, or the LSN it asks for is no
   longer in the leader's log because a checkpoint reset it.
2. **Why is the epoch random and per run, not stored?**
   It needs no format and changes whenever the leader's history might have changed outside the
   stream, which is exactly when a follower must start over.
3. **What happens if the follower crashes halfway through installing a snapshot?**
   Its store holds either the old data file or the snapshot, each with a log that starts after its
   largest page LSN, and its next subscribe catches up from there.
4. **Why does the follower write the replica marker after the install, not before?**
   A marker written first could name an epoch whose data the store does not hold yet; written
   after, it only ever claims what is installed. An absent marker costs one more snapshot.

### Exercises

1. **Goal:** add a `ReplServer` test where the leader checkpoints twice while a follower is
   stopped and the restarted follower installs exactly one snapshot.
   **Files:** a test file of your own in `tests/m11_repl`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M11_ReplServer' --output-on-failure`
   Done when every `ReplServer` test passes.
2. **Goal:** make the follower remove a leftover `<store>.repl-snapshot` when it starts, and test
   that a server start with one present leaves none.
   **Files:** `tools/server/replication.cpp` and a test file of your own in `tests/m11_repl`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M11_' --output-on-failure`
   Done when every `M11_` test passes.

## Part 3: Read-only followers and the kill -9 proof

### How it works here

`--follow-host` and `--follow-port` make a server a follower. It answers every read as any server
does and refuses `add-user`, `add-friend`, `remove-friend`, `begin`, `commit` and `rollback` with
code 2 and `refused: this server is a read-only follower of <host>:<port>`; `checkpoint` changes no
data and keeps the follower's log short, so it runs. The `graphstore` CLI refuses its writes and
`load`, in the argv form and in the shell, on a store that has `<store>.replica`, and
`graphstore_server` without `--follow-host` refuses to start on it with exit 2. A `role` request
answers `role=standalone`, `role=leader epoch=<hex> next_lsn=<n>` or
`role=follower leader=<host>:<port> applied_lsn=<n> connected=<yes|no> snapshots=<n> epoch=<hex|->
broken=<yes|no>`.

The follower thread applies each batch and each snapshot under the server gate held alone, so no
request sees the store half applied. A new follower store is made with `graphstore load` and any
users file; it has no marker, so its first subscribe installs a snapshot over that content.

`tools/server/repl_kill9_loop.sh` runs a leader and a follower, writes through the leader with
`graphstore_loadgen writer` and kills the leader or the follower with `kill -9` at a seeded
moment. With `--kill follower` it starts the follower again against the same running leader,
stops the writer without stopping the leader, waits until the follower is level with that leader
run (`connected=yes`, the leader's epoch and `applied_lsn` equal to the leader's `next_lsn` minus
1, twice in a row), and records that follower run's `snapshots`, which stays 0 when the leader's
log still holds what the follower missed. With `--kill leader`, odd rounds kill the leader under
the running writer and even rounds stop the writer first and wait until the follower is level. It
then waits until the follower has seen the leader go, records its `applied_lsn`, starts the leader
on the crashed store to read the last LSN it kept, and checks that the follower is not past it
and that the follower store holds no user or friend the leader store lacks. When the two LSNs are
equal, which even rounds require, it also compares the two stores line by line. Then a new
follower process installs a snapshot of the restarted leader. Each round then checks every acknowledged write in the leader store and every
`user` and `friends` answer of the follower store against the leader's.

### Why this way

Explicit flags keep a server with neither of them exactly as it was, every locked server test
included. Refusing writes on a follower store everywhere, on the follower server, in every CLI
route and by refusing a server start without `--follow-host`, keeps a follower from diverging,
which the epoch check cannot detect. The role line gives tests and
the loop a way to wait for catch-up without guessing at timings.

A leader send to a follower that stops reading without closing would block forever, so each one
is non-blocking, polls the wake pipe and gives up after `replSendTimeoutMs` without progress,
which frees the slot and keeps `stop()` prompt.

### Alternatives considered

- Automatic failover, promoting a follower when the leader dies. Rejected: not approved, and it
  needs elections or a lease to stay safe.
- Followers that accept writes and forward them to the leader. Rejected: two write paths and a
  window in which a client reads its own write nowhere.
- A blocking send to followers with a socket send timeout. Rejected: a timeout option does not
  wake on `stop()`, so a stuck follower would still hold the shutdown.

### Interview questions

1. **How does the test know the follower caught up?**
   It waits until the follower's role line shows `connected=yes`, the leader's epoch and
   `applied_lsn` equal to the leader's `next_lsn` minus 1, with the writer stopped, so both name
   the same last record of the same leader run. `connected=yes` alone is not enough: before the
   first frame of a subscription, or during a snapshot, the follower may still hold the previous
   run's state.
2. **Why is `checkpoint` allowed on a follower?**
   It writes no new data, only flushes pages and resets the log at the same next LSN, and it keeps
   the follower's log from growing.
3. **What does the kill -9 loop prove for a killed follower, and for a killed leader?**
   A follower killed with `kill -9` while it streams comes back, against the same running leader,
   from a state of that leader's history, catches up by streaming with no snapshot while the
   leader's log still holds what it missed, and then matches the leader line for line; the
   committed raw file shows `snapshots=0` in every round. For a killed leader, every round of its
   raw file shows the follower no further than the last LSN the restarted leader kept and holding
   no user or friend the leader store lacks. In the 10 even rounds, where the follower was level
   before the kill, the restarted leader kept exactly the follower's last LSN and the two stores
   match line by line, so the leader's recovery kept every record it had shipped. The loop does
   not aim its kills at an install; the crash points of the install and of the apply are covered
   by the `ReplFollower` crash-point tests.
4. **Why is the follower's apply done under the server gate held alone?**
   `user` and `stats` read the in-memory `Network` without a latch, and an apply replaces that
   `Network`, so no request may run during it.

### Exercises

1. **Goal:** add a follower test that `checkpoint` answers `checkpoint ok` and the follower then
   still catches up with later writes.
   **Files:** a test file of your own in `tests/m11_repl`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M11_ReplServer' --output-on-failure`
   Done when every `ReplServer` test passes.
2. **Goal:** add a `lag` field to the follower's role line, the leader's next LSN from the last
   heartbeat minus 1 minus `applied_lsn`, and test it with a stopped leader.
   **Files:** `tools/server/replication.h`, `tools/server/replication.cpp`,
   `tools/server/server.cpp` and a test file of your own in `tests/m11_repl`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R '^M11_' --output-on-failure`
   Done when every `M11_` test passes.
