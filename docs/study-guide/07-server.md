# GraphStore study guide, part 7: TCP server and wire protocol

This guide covers milestone 8: `graphstore_server`, the GSP1 wire protocol it speaks, and how the
durability promise of the CLI carries over the network. Each part says how the code works, why it
was built that way, what else was considered, likely interview questions with answers, and exercises
to code yourself. Run the quickstart in the README first, so a configured `build` directory exists
before you try the Check commands. Tests you write for the server go in files of your own under
`tests/server_tools`, added to `graphstore_server_tests` in `tests/server_tools/CMakeLists.txt`.
Keep the `ServerProtocol` or `ServerCore` suite names, or an `M8_` prefix for a smoke test: other
ctests count tests by name patterns, and another prefix can match one of them. Measured results are
in [docs/measurements.md](../measurements.md).

## Part 1: The wire protocol

### How it works here

`tools/server/protocol.h` defines GSP1. A client opens a TCP connection and sends the four bytes
`GSP1`. From then on every message in either direction is a frame: four bytes of payload length,
most significant byte first, then the payload. The server's first frame is a greeting, a response
with code 0. A request payload is one command line, exactly what you would type in
`graphstore shell`, and the server splits it into words as the shell does: on spaces, tabs and
carriage returns, with no quoting or escapes. A response payload is one byte of exit code, four bytes of stdout length, the
stdout bytes, and then the stderr bytes, which run to the end of the payload.

`encodeRequest` and `encodeResponse` write the lengths with explicit shifts, so the bytes are the
same on any host. `readFrame` reads the four length bytes, compares the length with a cap before
it allocates anything, and only then reads the payload with `readExact`, which loops until it has
every byte, because one `recv` may return part of a frame. `sendAll` loops the same way over
partial sends. `decodeResponse` refuses a payload too short for its header or whose stdout length
runs past its end.

Codes 0 to 4 are the CLI exit codes. Two more are new: 5 for a server at its connection cap and 6
for a protocol or connection error.

### Why this way

TCP is a byte stream, not a message stream. The CLI prints an answer as one or more lines on two
streams and ends it by exiting, which a long-lived connection cannot do. A length prefix marks
where each answer ends without scanning for a delimiter that the payload might contain. Putting
the code, stdout and stderr in one frame lets `graphstore_client` print exactly what
`graphstore` prints and exit with the same code, so a script can swap one for the other. One gap
remains: `graphstore_client` joins its arguments with spaces and the server splits the line again.
A name in `add-user` still gets the CLI's answer, because `add-user` joins its name words either
way, but an argument with a tab or carriage return, which the CLI refuses, or a number argument
holding a space does not.

The magic bytes let the server drop a peer that speaks another protocol (an HTTP request, a port
scanner) with one error frame, so its first bytes are never read as a frame length. The request
cap is checked before the payload is read, so a peer cannot make the server allocate a buffer of
its choosing.

### Alternatives considered

- HTTP with JSON, or gRPC. Both need a third-party library or a large hand-written parser, and
  the project's rule is the standard library and the operating system only.
- Newline-delimited text. A name or an error message with a line end in it would break the
  framing, and the client could not tell where stdout ends and stderr starts.
- A binary encoding per command. It would need a second parser and a second set of tests, while
  reusing the shell's word splitting keeps one parser and one set of answers.
- A length prefix in host byte order. A client and server of different endianness would read
  different lengths.

### Interview questions

1. **Why does a stream protocol need framing at all?**
   TCP delivers bytes in order but keeps no message boundaries: one `send` can arrive as several
   `recv` results and two sends can arrive as one. The reader needs a rule for where a message
   ends, here a length prefix.
2. **What does the request cap protect against?**
   Without it a peer could send a huge length and make the server allocate that much before it
   checks anything. The cap is compared with the length before any allocation.
3. **Why are the lengths written with shifts and not by copying a `uint32_t`?**
   Copying the integer writes it in the host's byte order. Shifts write the most significant byte
   first everywhere, which is the protocol's order.
4. **Why does the response carry stdout and stderr apart?**
   The CLI keeps them apart and scripts read them apart: answers on stdout, reasons on stderr.
   Merging them would make the client's output differ from the CLI's.

### Exercises

1. **Goal:** add a test that a request line holding a NUL byte is answered as the CLI answers the
   same words.
   **Files:** a test file of your own in `tests/server_tools`, suite `ServerCore`.
   **Check:** `cmake --build build -j2 && build/tests/server_tools/graphstore_server_tests --gtest_filter='ServerCore.*'`
   Done when every `ServerCore` test passes.
2. **Goal:** write a small client in a language of your choice that sends the magic, reads the
   greeting and runs `stats`, using only that language's socket library.
   **Files:** anywhere outside the repo.
   **Check:** start `build/tools/server/graphstore_server` on a loaded store and compare your
   client's output with `build/tools/server/graphstore_client --port <port> stats`.
   Done when both print the same lines.

## Part 2: The concurrent server

### How it works here

`Server::start` (`tools/server/server.cpp`) binds and listens, then `run` loops on `poll` over the
listening socket and a wake pipe. Each accepted connection gets its own `std::thread` while fewer
than `--max-connections` are open; above the cap the acceptor sends one busy frame and closes the
socket. A connection thread reads the magic, sends the greeting, then reads one request frame at
a time and answers it. A connection that sends no request for the idle timeout (`--idle-timeout`,
default in `tools/server/README.md`) gets one code 6 idle frame and is closed, which frees its
slot.

Each request runs `cli::runCommand`, the same function the CLI and the shell run, with two
`std::ostringstream`s for stdout and stderr. Around that call the server takes its gate, a
`storage::SharedLatch`: alone for `add-user`, `add-friend`, `remove-friend`, `checkpoint`,
`commit` and `rollback` (inside an open transaction the first three only queue a change and take
it shared, see [part 8](08-transactions.md)), shared for everything else. The gate is released before the response is sent.

To stop, the program blocks SIGINT and SIGTERM in every thread and a dedicated thread waits for
them with `sigwait`, then calls `stop()`. `stop()` writes one byte to the wake pipe and never reads
it back, so the pipe stays readable. The acceptor and every connection thread poll the pipe beside
their socket, so all of them wake. A request already inside `runCommand` finishes, and its
response is sent whole, before the thread exits. No send is interrupted, so a client that has
stopped reading a large response holds the stop until it reads on or goes away. `run` joins every
connection thread before it returns, and the program closes the store.

### Why this way

`DurableNetwork` already allows parallel readers and one writer. Two commands, `user` and
`stats`, read `DurableNetwork::network()` without a latch, which is safe in the single-threaded
CLI but a data race beside a write. The gate fixes that without changing the engine: no write runs
while any command holds the gate shared. Writes lose nothing, because `DurableNetwork` serializes
them anyway. The gate is a `SharedLatch` because it prefers writers on every platform, while
glibc's `std::shared_mutex` prefers readers and could starve writers on the Linux CI.

One thread per connection keeps each request a straight line of blocking calls that
ThreadSanitizer can check, and the cap bounds the threads. The wake pipe works the same on Linux
and macOS: a readable pipe wakes every `poll` that watches it.

### Alternatives considered

- One mutex around every command. Correct, but reads would run one at a time and the load test
  could only show a flat line.
- An event loop with `epoll` (Linux) or `kqueue` (macOS), or a `poll` reactor with a worker pool.
  Two backends or a hand-off queue for a handful of clients, and more places to lose a response.
- Waking blocked threads by calling `shutdown` or `close` on their sockets. The wake-up behaviour
  differs between Linux and macOS, and closing an fd another thread uses races with fd reuse.
- A signal handler that sets a flag. A blocked `recv` does not see the flag, and a handler may
  call almost nothing.

### Interview questions

1. **What is the lock order, and why must the gate never be taken inside a `DurableNetwork`
   call?**
   Server gate, then `DurableNetwork` latch, then store latch. `SharedLatch` is not recursive and
   prefers writers, so taking the gate while holding a lower latch could deadlock against a
   writer waiting on the gate.
2. **Why does a write hold the gate alone if `DurableNetwork` already serializes writes?**
   Because `user` and `stats` read the in-memory network with no latch. The gate is what keeps a
   write from changing that network while they read it.
3. **What happens to a client that connects when the server is full?**
   The acceptor sends one code 5 frame naming the cap and closes the connection, so the client
   fails at once with exit 5 and does not hang.
4. **Why does a busy or protocol-error close drain the peer's bytes first?**
   Closing a socket with unread bytes makes TCP send a reset, which can destroy the error frame
   before the peer reads it. The server shuts down its write side and reads and drops what the
   peer sent: after a protocol error it waits a short time for more, after a busy frame it takes
   only what has already arrived. Then it closes.

### Exercises

1. **Goal:** add a command `ping` that answers `pong` without taking the gate, and test it under
   ThreadSanitizer beside writes.
   **Files:** `tools/server/server.cpp` and a test file of your own, suite `ServerCore`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R ServerCore --output-on-failure`
   Done when every `ServerCore` test passes.
2. **Goal:** add a separate, shorter limit for the wait before a connection's first request, and a
   test that a connection which never sends is closed by it while one that keeps sending is not.
   **Files:** `tools/server/protocol.cpp`, `tools/server/server.cpp` and a test file of your own.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R 'ServerCore|M8_2' --output-on-failure`
   Done when the server tests and smokes pass.

## Part 3: Durability and load over the network

### How it works here

A command prints `added` only after the store synced the log record, and the server sends a response
only after the command returned. So an acknowledged write over the network is as durable as a
printed CLI line. `tools/server/net_kill9_loop.sh` tests that. Each round starts a server, starts
`graphstore_loadgen writer`, which adds users and befriends pairs of its own new users and appends
one line per acknowledged change to an ack log, and kills the server with `kill -9` after a seeded
delay. The writer gets a new seed in each round. It requires `--seed` because `run` and `writer`
share one set of target flags, and the flag does not change what it writes. Every user name is
`k9 w<i> n<k>`, so rounds repeat names: a user lost in round r can get its id back in a later round
under the same name and look present. `net_kill9_verify.sh` then opens the store with the
`graphstore` CLI, not the server, and checks every acknowledged user and friendship and the index,
over the ack logs of every round so far. So a user lost in round r fails round r before that can
happen. A round also fails when the writer reports a refused write or exits with a status other than
0, so a round in which the kill landed before the writer connected cannot pass with nothing checked.

`tools/server/m8_suite.sh` measures load. It generates and loads one store, starts one server and
runs `graphstore_loadgen run` for each client count, first with reads only (`friends` and `user`
on seeded ids) and then mixed, with every tenth request a write. Each request is timed from
before the send to after the decoded response; the run line gives requests per second and the
median and nearest-rank tail latency.

### Why this way

Checking through the CLI after the server process is dead uses a second, independent open path
and proves the kill released the store's lock. The verifier is a separate script so a test can
feed it a doctored ack log and see it fail; a checker that always passes is worthless.

The writer befriends only users it created itself, each pair once. Befriending an existing pair is
a store refusal, so with this rule every write must succeed and any refused write is a real error.
The load runs read first, on the store as generated, and the mixed runs then grow it by known
amounts. The numbers are single runs on one shared machine over loopback, so they show the shape of
the system, not its capacity.

### Alternatives considered

- Killing the load generator and leaving the server running. It would test nothing about the
  store; the server holds the store and is the process whose crash matters.
- Verifying through the restarted server. That would reuse the code under test to check itself.
- Random writes between any users. Repeated pairs would be refused, and errors would hide real
  failures.
- Timing on the server side. It would leave out the network and framing cost a client pays.

### Interview questions

1. **What exactly does an acknowledgement promise, and what makes the promise hold?**
   That the change survives a crash of the server. The response is sent after `runCommand`
   returned, which is after `DurableNetwork` returned Ok, which is after the log record was
   synced.
2. **A write was in flight when the server died. Is it in the store?**
   Maybe. It may have been synced before the kill or not. The writer logs only acknowledged
   changes, so the check covers what was promised and allows either outcome for the one in
   flight.
3. **Why open the store with the CLI and not the server after the kill?**
   An independent reader catches bugs a self-check would share, and a successful open shows the
   killed process left no lock behind.
4. **Why is the tail latency reported as nearest rank in integer arithmetic?**
   So the value is always one of the measured samples and two runs of the same data give the same
   number, with no floating-point interpolation.

### Exercises

1. **Goal:** add a `remove-friend` step to the writer's pairing rule and extend the verifier to
   check that a removed friendship stays removed after the kill.
   **Files:** `tools/server/loadgen_main.cpp`, `tools/server/net_kill9_verify.sh` and a copy of the
   `M8_3S5_verifyCatchesLoss` smoke in `tests/server_tools/CMakeLists.txt`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R 'M8_3S' --output-on-failure`
   Done when the smokes pass.
2. **Goal:** run `m8_suite.sh` on a small store with client counts of your choice and explain the
   shape of the read and mixed rows.
   **Files:** none in the repo; write the outdir under `build`.
   **Check:** `sh tools/server/m8_suite.sh build build/m8try build/m8try-out --users 1000 --friendships 5000 --seed 1 --requests 1000 --clients 1,2,4`
   Done when you can say why the mixed rows differ from the read rows.
