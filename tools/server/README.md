# tools/server

`graphstore_server` serves one GraphStore store to other processes over TCP. `graphstore_client`
sends it commands, one at a time or as a stdin session, and `graphstore_loadgen` drives it from
many connections for the load test and the network `kill -9` loop. All three are built on the
`graphstore_server_core` library (`protocol.h`, `server.h`, `client.h`), which serves a
`DurableNetwork` through the command code of `graphstore_cli_core` and uses only the C++ standard
library and POSIX sockets, plus the system TLS library in the opt-in TLS build (see
[Authentication and TLS](#authentication-and-tls)).

## Protocol

GSP1, every integer unsigned and big-endian:

- The client opens with the four bytes `G` `S` `P` `1`.
- Every later message, in either direction, is a frame: a u32 payload length, then the payload.
- The server answers the magic with a greeting response: code 0, stdout
  `graphstore_server protocol=1` and a line end (`graphstore_server protocol=1 auth=token` when it
  takes a token), empty stderr.
- A request payload is one command line as `graphstore shell` reads it, without the store word.
  The server splits it with `splitWords`, as the shell does: on spaces, tabs and carriage
  returns, with no quoting or escapes.
- A response payload is a u8 exit code, a u32 stdout length, the stdout bytes, and then the stderr
  bytes, which fill the rest of the payload.
- Caps: a request payload of up to 65536 bytes is served; a longer length is answered with code 6
  before its payload is read, and the connection is closed. A client refuses a response payload
  above 268435456 bytes, so a command whose answer would be larger gets code 6
  `protocol: response of <N> bytes is above the cap of 268435456` instead.
- Idle timeout: a connection that sends no bytes for `--idle-timeout S` seconds (default 300, 0
  for no limit, at most 86400) while the server waits for its magic or its next request gets one
  code 6 frame `idle: no request for <S> seconds; connection closed` and is closed, which frees its
  slot at once. A request that arrives in time resets the wait. Before the greeting and the auth
  line are done, one deadline counts from the accept: the TLS handshake, the magic, the greeting
  and the auth frame together get `S` seconds, however the peer spaces its bytes, so a peer without
  the token holds a slot for at most `S` seconds. After that the wait restarts on every byte
  received, inside a frame too, so an authenticated client that keeps sending a byte now and then
  keeps its slot. A response the client takes no byte of for `S` seconds is abandoned and the
  connection closed, which frees the slot. With `S` 0 none of these waits is bounded.
- Codes: 0 to 4 are the exit codes of the `graphstore` CLI (0 done, 2 usage, 3 users file, 4 store
  error); a stdin session of `graphstore_client` exits 1 when a command failed. 5 means busy: the
  server is at its connection cap, sends one code 5 frame naming the cap, with no greeting, and
  closes. 6 means a protocol or connection error: a bad magic or an oversized request gets one
  code 6 frame naming the reason before the close, and the client programs exit 6 when they cannot
  connect or the server ends a connection mid-frame. `graphstore_server` itself exits 6 when it
  cannot bind or listen on its address or cannot block its stop signals, 4 when `poll` on its
  listening socket fails, as for a store error, and 2 when it is started without `--follow-host`
  on a store that has `<store>.replica`.

`begin`, `commit` and `rollback` work on each connection as in `graphstore shell`: a connection
has at most one transaction, its queued `add-user`, `add-friend` and `remove-friend` lines answer
`queued ...` and are invisible to every other connection until `commit` answers
`committed changes=<n>`. A commit refused because another change committed after its `begin`
answers code 4 with the `Conflict` message. A transaction still open when its connection ends, by
the client, the idle timeout or a stop, is rolled back. `begin` and queued changes hold the gate
shared, since they only read; `commit` and `rollback` hold it alone.

## Replication

- `--leader` serves `repl-follow <epoch|-> <next-lsn>`. The connection that sends it becomes a
  stream of code 0 response frames whose stdout is one binary message each (`replication.h`):
  `Records` (whole closed log groups, raw), `SnapshotBegin`, `SnapshotChunk`, `SnapshotEnd` and
  `Heartbeat`. A server without `--leader` answers `repl-follow` with code 2
  `repl-follow: this server is not a leader`.
- `--follow-host H --follow-port P` (both or neither, not with `--leader`) makes a read-only
  follower: `add-user`, `add-friend`, `remove-friend`, `begin`, `commit` and `rollback` get code 2
  `refused: this server is a read-only follower of <H>:<P>`; reads and `checkpoint` run. A thread
  subscribes to the leader, applies each batch and installs each snapshot under the gate held
  alone, and reconnects after a failure or after `kReplReadTimeoutMs` of silence. The connect and
  the greeting wait at most `kReplReadTimeoutMs` each and watch the wake pipe, so stopping a
  follower is prompt while its leader is stopped or hung. The wait before the next subscribe is
  `kReplReconnectMs` after a subscription that applied a batch, installed a snapshot or took a
  heartbeat, and doubles after each one that did not, up to `kReplMaxReconnectMs`, so a fault that
  lasts (a full disk, a refused token, a leader that is down) costs the leader at most one
  subscription, and possibly one snapshot, a minute. A cause that repeats is written to stderr
  once until a subscription makes progress, and a snapshot file the follower cannot open is named
  with the reason when its `SnapshotBegin` arrives.
- An apply or install that fails after the store began to change leaves the follower's graph
  handle broken: the thread stops subscribing until the server is restarted, the role line shows
  `broken=yes`, and every read and `checkpoint` gets code 4 with the cause, ending in `reopen the
  store`, instead of an answer from an emptied graph; `role` still answers, and the writes,
  `load` and `repl-follow` keep their code 2 refusals. A failure before the store changed (a
  batch or snapshot refused by its checks) leaves the handle whole, and the follower reconnects. A shipped batch is checked record by record
  before the store changes, so a damaged batch is refused with the store unchanged.
- `role` answers `role=standalone`, `role=leader epoch=<hex> next_lsn=<n>` or
  `role=follower leader=<H>:<P> applied_lsn=<n> connected=<yes|no> snapshots=<n> epoch=<hex|->
  broken=<yes|no>`. `connected=yes` means the current subscription has received the leader's
  first heartbeat or record batch, or installed its snapshot; frames of a snapshot still in
  transfer do not count, so `connected=yes`, the leader's epoch and `applied_lsn` equal to the
  leader's `next_lsn` minus 1 mean caught up with that leader run. `epoch` is the epoch that
  subscription confirmed, `-` while not connected. A leader sends its first heartbeat at once.
- A leader sends a snapshot of its data file, read through its buffer pool, when the follower
  names no epoch, another epoch or an LSN that precedes its log's start. The epoch is drawn at
  random when the leader starts, so every leader restart costs each follower one snapshot. After a
  snapshot the follower writes `<store>.replica` with that epoch, through a temp file synced
  before the rename and a directory sync after it; the CLI refuses writes and `load`
  on a store that has it, and the server refuses to start on it without `--follow-host`.
- A leader holds at most one snapshot copy in memory: a stream builds and sends a snapshot only
  while it holds the leader's snapshot slot, and a stream that needs one while another is in
  flight waits, watching the wake pipe and its socket every `kReplPollMs`. The holder keeps the
  slot for its whole transfer, however slowly its follower reads: `kReplSendTimeoutMs` drops only
  a follower that stops reading altogether. Waiting streams are not queued: a waiting follower
  hears nothing, drops the subscription after `kReplReadTimeoutMs`, resubscribes after its
  reconnect wait, and whichever stream finds the slot free next takes it. Without
  `--token-file` any client that can reach a leader can take the slot with `repl-follow`.
- A new follower store is made with `graphstore load <store> <users-file>`, with any valid users
  file: the follower opens its store without create like every server, so a missing store exits 4
  with the no-store line, and a store with no marker gets a snapshot on its first subscribe that
  overwrites what the load wrote.
- Each follower stream holds one connection slot of `--max-connections` on the leader and is not
  covered by the idle timeout, which applies only to waits for requests.
- `--checkpoint-records C`, a whole number from 1 to 4294967296, sets the log record count at
  which a write first checkpoints the store (`DurableOptions::checkpointRecords`, default 4096);
  any other value exits 2. A checkpoint resets the log, so a follower whose next LSN it cut off
  gets a snapshot on its next subscribe; a larger C keeps more of the log for followers to
  stream from, at the cost of a longer log and a longer recovery. `repl_kill9_loop.sh` starts the
  leader with `--checkpoint-records 1000000` in follower mode, so no round checkpoints.
- Design defaults: snapshot chunks of 1 MiB (`kReplChunkBytes`), record batches of up to 4 MiB
  (`kReplBatchBytes`), a log check every 50 ms when idle (`kReplPollMs`), a heartbeat every 1000 ms
  (`kReplHeartbeatMs`), a reconnect after 5000 ms of silence (`kReplReadTimeoutMs`, at least four
  heartbeats by a `static_assert`), 1000 ms before the next subscribe (`kReplReconnectMs`),
  doubling after each subscription that made no progress up to 60000 ms (`kReplMaxReconnectMs`), and a
  follower that takes no bytes for 30000 ms (`kReplSendTimeoutMs`, `ServerOptions::replSendTimeoutMs`)
  is dropped, which frees its slot.
- With any of these flags, or the authentication and TLS flags below, the server prints one more
  line after the listening line:
  `settings idle_timeout_s=<S> role=<standalone|leader|follower> auth=<off|token> tls=<off|on>`.
- Without `--token-file` a leader serves its whole store, and every other command, to anyone who
  can reach its address; it listens on the loopback address unless `--host` says otherwise. With
  one, `repl-follow` is served only after the auth line, so a follower needs
  `--follow-token-file`, and `--follow-tls-ca` when the leader serves TLS.

## Authentication and TLS

- `--token-file F` reads a pre-shared token from the first line of F: a regular file with no
  permission bit for group or others (`chmod 600`), opened without following a final symlink,
  whose first line holds 16 to 1024 printable non-space ASCII bytes. Any other file exits 2 with a
  line naming the file and the rule, never its content. The token never comes from argv and is
  never printed.
- With a token the greeting ends `auth=token` and the first request of every connection must be
  `auth <token>`, compared in constant time over the token's length. A match answers code 0
  `auth ok`; a wrong token or any other first request gets one code 6 `auth: refused` frame and a
  close. `graphstore_client` without `--token-file` stops at an `auth=token` greeting, before it
  sends any request, with exit 6 and `<host>:<port>: the server needs a token (--token-file)`.
  A server without a token answers an `auth` line with code 2
  `auth: the server takes no token`. Failed attempts are not rate limited, which is why the token
  has a minimum length.
- A token over plaintext is refused before any socket exists: `graphstore_server` with
  `--token-file` and no `--tls-cert`, `graphstore_client` with `--token-file` and no `--tls-ca`
  and a follower with `--follow-token-file` and no `--follow-tls-ca` each exit 2 with a line
  `refused: --token-file sends the token in plaintext; use TLS (...) or pass --allow-plaintext-auth`
  (naming `--follow-token-file` for a follower), unless `--allow-plaintext-auth` is given.
- TLS is in the build only with `-DGRAPHSTORE_TLS=ON`, which links the system's TLS library
  (OpenSSL 3) into `graphstore_server_core` and nothing else; the default build compiles
  `tls_stub.cpp`, so every TLS flag there exits 2 with
  `built without TLS (configure with -DGRAPHSTORE_TLS=ON)`. The library code is
  `tls/tls_stream.cpp`, behind the `Stream` of `stream.h`, so no other file names a TLS type.
- The system TLS library is used because a hand-written TLS would be new, unreviewed
  cryptographic code, and a TLS sidecar (a proxy in front of a plaintext server) would leave the
  token in plaintext on the hop between proxy and server and would need a second program to run
  and configure. The library keeps the handshake, the certificate checks and the record layer in
  code with years of review, and the opt-in option keeps it out of the default build and the
  engine.
- `--tls-cert F --tls-key F` (both or neither) serve TLS 1.3 only. `graphstore_client --tls-ca F`
  and a follower's `--follow-tls-ca F` verify the server's certificate against that CA and the
  IPv4 address they dialed. A plaintext client that reaches a TLS server gets one plaintext code 6
  frame, `protocol: this server takes TLS connections only`. A TLS client that reaches a server at
  its connection cap reads the plaintext busy frame the server sends before any handshake and exits
  5 with the busy line, as a plaintext client does. That plaintext reply, length and payload
  together, must arrive within one handshake bound from the moment it is seen, however its bytes
  trickle in, and is capped at 4096 bytes (`kMaxPlainReplyBytes`); a larger, stalled or slower one
  exits 6 naming the server. A handshake that fails on an OS error with no TLS reason names that
  error (such as a connection reset by the peer). A certificate or key that the library
  refuses exits 6 with a line naming the file.
- Every TLS handshake, read and write runs on a non-blocking socket in a `poll` loop with the wake
  pipe and a timeout: the server's first-byte check, handshake, magic, greeting and auth line
  share one idle timeout from the accept, so a peer that never finishes them holds its slot for at
  most that long, a follower's gets its own wake
  pipe and `kReplReadTimeoutMs`, and `graphstore_client`'s gets `kClientHandshakeTimeoutMs`
  (10000 ms), after which it exits 6 naming the server. `graphstore_client` bounds its connect,
  its greeting read and its auth answer by the same 10000 ms on plaintext too; the answers to its
  commands wait without limit.

`load` is refused with code 2 and
`load: not served over the network; load the store with graphstore load before starting the server`.

## Invariants

- An acknowledged write is durable. The server sends a response only after the command returned,
  and a command prints `added` or `removed` only after the store synced the log record, so an
  acknowledged change survives `kill -9` of the server as a printed CLI line does.
- Lock order: the server gate, then the `DurableNetwork` latch, then the store latch. The gate is
  taken once per request around the whole command and never inside a `DurableNetwork` call.
  `SharedLatch` is not recursive and prefers writers, so taking the gate under a lower latch can
  deadlock against a writer waiting on the gate.
- `add-user`, `add-friend`, `remove-friend`, `checkpoint`, `commit` and `rollback` hold the gate
  alone, except that `add-user`, `add-friend` and `remove-friend` inside an open transaction only
  queue and hold it shared; every other command holds it shared. `user` and `stats` read `DurableNetwork::network()` without a latch,
  so no change may run beside them. A new command that changes the store joins that list in
  `server.cpp`.
- Each socket is closed only by the thread that owns it: the acceptor for a busy connection, the
  connection's own thread otherwise. A connection's thread frees its slot as it exits, not when the
  acceptor joins it, so a closed slot is reusable at once.
- SIGPIPE never kills a process: the sockets send with `MSG_NOSIGNAL` or set `SO_NOSIGPIPE`. In the
  TLS build the TLS library writes through a socket BIO of `tls/tls_stream.cpp` that sends with
  `MSG_NOSIGNAL` where the OS has it, and every TLS socket gets `SO_NOSIGPIPE` where the OS has
  that instead, so the library's own `write()` is never used. The library suppresses it per socket
  because it also runs inside the gtest process, which must not set process-wide signal state; the
  three programs ignore SIGPIPE as well.
- A response is built in full before it is sent, and stopping the server never interrupts a send,
  so a stop leaves no truncated frame for a peer that keeps reading. The stop therefore waits for
  a peer that has stopped reading a large response until that peer reads on, goes away or takes no
  byte for one idle timeout, when its connection is closed mid-frame; with `--idle-timeout 0`
  SIGTERM can leave the process waiting, and an operator who cannot wait sends SIGKILL, which the
  durability invariant above makes safe.
- `graphstore_client` joins its argument words with spaces and the server splits the line again,
  so an argument that holds whitespace arrives as several words. A name in `add-user` still gets
  the CLI's answer, because `add-user` joins its name words with single spaces either way, but an
  argument with a tab or carriage return, which the CLI refuses, or a number argument holding a
  space does not.

## Decisions

- One thread per connection under a cap (`--max-connections`, default 64, room for the load test's
  clients and control connections with a bounded number of thread stacks, at most 4096 so a
  connection flood cannot make threads without limit), not an event loop:
  blocking reads and writes keep each request path straight and checkable under ThreadSanitizer, and
  a `poll` reactor or `epoll`/`kqueue` would need two backends or a hand-off queue for a handful of
  load clients. Over the cap a client gets a busy frame at once and does not wait.
- Codes 0 to 4 keep the CLI's meanings so a script can swap `graphstore` for `graphstore_client`.
  Busy and connection failure have codes of their own because an operator acts on them
  differently: retry later, or check the address.
- The gate is `storage::SharedLatch`, not `std::shared_mutex`: glibc's rwlock prefers readers, so
  writers could starve on the Linux CI while macOS behaves otherwise. `DurableNetwork` already
  runs one writer at a time, so the gate costs no write concurrency.
- `stop()` writes one byte to a pipe that is never drained. The acceptor and every connection
  poll it beside their socket, so one write wakes all of them on Linux and macOS alike; waking a
  blocked read with `shutdown` or `close` behaves differently between the two and races with fd
  reuse. SIGINT and SIGTERM are blocked in every thread and taken by one thread with `sigwait`,
  which can call `stop()` like any other code.
- `load` is refused: it reads any path on the server's machine and echoes that file's diagnostics,
  and its holds-users check and replace are two steps a concurrent write can split.
- Loopback and a kernel-chosen port by default: authentication and TLS are opt-in, and port 0
  lets parallel tests and scripts never collide. Scripts read the port from the `listening` line.
  Hosts are IPv4 literals parsed with `inet_pton`, so no name resolver is needed.
- `TCP_NODELAY` on every connection: each request and response is one small write, and with
  Nagle's algorithm and delayed acknowledgements the load test would time TCP timers.
- An idle timeout of 300 seconds by default: it outlasts every server test and an interactive
  client session while still reclaiming the slots of abandoned clients. After auth it is measured
  per wait for request bytes, and per wait for room to send, in the same `poll` that watches the
  stop pipe; before auth it is one deadline from the accept, so trickled bytes cannot stretch it.
  The cap of 86400 keeps `S * 1000` inside the `int` timeout `poll` takes, and a longer limit frees
  nothing an operator would wait for. The code 6 frame tells a client why its next call fails,
  which a bare reset does not.
- `graphstore_loadgen` and the load scripts live here, not in `tools/bench`, because they need
  this directory's socket client and its socket include allow-list.
- The store checks of the CLI (`storeExists`, `checkStoreForOpen` in `tools/cli/commands.h`) run
  before the server opens a store, for their messages, and the open passes
  `DurableOptions::createIfMissing` false, so a store removed between the check and the open exits
  4 with the no-store line and is never recreated.

## Scripts

- `sh tools/server/m8_suite.sh <build-dir> <workdir> <outdir> --users N --friendships M --seed S
  --requests R --clients C1,C2,...` generates and loads one store, starts one server, runs
  `graphstore_loadgen run` in read mode and then mixed mode for each client count, stops the
  server and verifies the store. It writes `<outdir>/m8-suite.txt` (the args line and one
  `step <name> exit=<code>` line per step) and `<outdir>/m8-server-load.txt` (the args, machine,
  info, load, listening, run, stopped, verify, stats and open lines). It refuses a non-empty
  workdir or outdir and deletes nothing.
- `sh tools/server/net_kill9_loop.sh <build-dir> <workdir> --rounds R --seed S --writers W --users U
  --friendships F` kills the server with `kill -9` at a seeded moment in each round while
  `graphstore_loadgen writer` writes through it, then checks every acknowledged change. It gives the
  writer the seed plus the round number; the writer requires and checks `--seed` because `run` and
  `writer` share one set of target flags, and the flag does not change what it writes. Every user
  name is `k9 w<i> n<k>`, so rounds repeat names: a user lost in round r can get its id back in a
  later round under the same name and look present. The loop checks the ack logs of every round so
  far after each round, which fails round r before that can happen. It prints one `round` line per
  round and a `SUMMARY` line, and exits 1 at the first failed round: one that lost an acknowledged
  change or left a bad index, or whose writer saw a refused write, was still running after the kill
  or exited with a status other than 0.
- `sh tools/server/m9_check.sh <build-dir> <workdir>` runs `graphstore shell`, `graphstore
  friends` and `graphstore_server` on a missing store and prints each exit code with the files left
  there, then holds the only slot of a `--idle-timeout 2 --max-connections 1` server with an idle
  client and prints `idle timeout_s=2 closed_after_ms=<measured>` and `slot_reused=<yes|no>`. It
  writes the raw lines of `docs/measurements/m9-hardening.txt` and exits 1 on any unexpected
  result.
- `sh tools/server/repl_kill9_loop.sh <build-dir> <workdir> --kill leader|follower --rounds R
  --seed S --writers W --users U --friendships F` runs a leader and a follower, writes through the
  leader with `graphstore_loadgen writer`, kills the chosen server with `kill -9` at a seeded moment
  in each round and restarts it, ends the writer (with `kill -9` in follower rounds and even
  leader rounds; in odd leader rounds the writer ends with the killed leader), waits until the
  follower's `applied_lsn` is the leader's `next_lsn` minus 1, and compares every acknowledged
  write with the leader store and every `user` and `friends` answer of the follower store with the
  leader store. It prints one `round` line per round and a `SUMMARY` line.
- `sh tools/server/m12_check.sh <build-dir> <workdir>`, on a build configured with
  `-DGRAPHSTORE_TLS=ON` and with relative paths, runs the plaintext refusal and a TLS server with
  a token against clients with no token, the wrong token, the right token, a CA that did not sign
  the server and no TLS, then scans every captured output for the tokens. It prints one
  `check <name> ... PASS|FAIL` line per check and a `SUMMARY` line, and removes the token, key and
  certificate files on exit.
- `sh tools/server/net_kill9_verify.sh <graphstore> <store> <ack-file>...` checks a store against
  writer ack logs through one `graphstore shell` session and prints
  `acked_users= acked_friendships= missing= users= index=`; it exits 0 only when nothing is
  missing and `verify` passed.
