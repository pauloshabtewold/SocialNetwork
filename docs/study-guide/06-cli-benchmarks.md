# GraphStore study guide, part 6: command-line tool and benchmarks

This guide covers milestone 6: the `graphstore` command-line tool and shell, the benchmark suite,
and how to read the numbers it produced. Each part says how the code works, why it was built that
way, what else was considered, likely interview questions with answers, and exercises to code
yourself. Run the quickstart in the README first, so a configured `build` directory exists before
you try the Check commands. Tests you write for the tool go in files of your own under
`tests/cli_tools`, added to `graphstore_cli_tests` in `tests/cli_tools/CMakeLists.txt`. Measured
results are in [docs/measurements.md](../measurements.md).

## Part 1: The command-line tool and the shell

### How it works here

`tools/cli/main.cpp` parses argv and nothing else. The mode comes first: `info`, `generate`,
`shell`, or a command name, and then the store path. An unknown command is refused before the
store is opened, so a typo never creates a store. Only `load` opens a path where no data file, log
or index exists, and it reads its users file before it opens the store, so a refused load creates
no file there; every other command and the shell refuse such a path. For a store command, `main` times
`DurableNetwork::open`, builds a `Session` (the store path, the open `DurableNetwork` and that open
time), runs the command or the shell, and calls `close` on every path.

The commands live in `tools/cli/commands.cpp`, built as the `graphstore_cli_core` library.
`runCommand` looks the first word up in a table of commands. Each entry has a name, its usage
text and a handler that takes the words after the name and two streams, `out` and `err`. A
handler checks its argument count, parses every id with `benchdata::parseWhole` and checks it
against `numUsers`, calls one `DurableNetwork` method and prints one `key=value` line. `runShell`
reads lines with `std::getline`, splits them with `splitWords`, skips blank and `#` lines, stops
at `quit`, `exit` or the end of input, and prefixes every stderr line of a failed command with
`error <command>: `.

`load` reads the users file into a fresh `Network` with `Network::readUsers`, refuses the whole
file if `readUsers` reports a problem, and then hands the `Network` to
`DurableNetwork::replaceWith`, which writes a fresh snapshot of the store. A store that already
holds users needs `--replace`. `generate` builds the graph with `benchdata::seedNetwork`
(`tools/bench/seed_network.h`), which draws rows in the order `benchdata::prepareStore` uses, so one
seed gives the same graph in `generate`, `graphstore_graph_bench`, `graphstore_lookup` and
`graphstore_read_threads`. It writes the users with `Network::writeUsers` and reads the file back
before it reports success.

Two output rules carry the crash story. An `added` or `removed` line is printed only after the
store returned Ok for that change, and stdout is flushed after every command. So the lines a
killed shell printed are exactly the changes it confirmed, and a reopen must hold every one.

### Why this way

Mode first, store second follows `graphstore_crash`, and it means a shell line is the argv form
without the store word, so both share one parser and one table.

The commands write to a `std::ostream&`, not directly to `std::cout`, so the GoogleTest suites run them
in process with `std::ostringstream` and compare every answer with the `Network` method behind it,
on many random graphs, without starting a process per check. The shell smokes still run the real
binary for argv, stdin, exit codes and `kill -9`.

The id check exists because `shortestPath`, `suggestFriends` and `distanceUser` answer an
out-of-range id with an empty result. Without it a typo would print `none`, as if the graph had no
path. The store's own refusals (a self-friendship, an existing friendship, removing a missing one)
are not checked twice: the store refuses them before it writes anything, with a message that
already names the store and the ids, and a copy of the rule in the tool could drift from it.

`load` refuses a partly bad file because `readUsers` keeps the users it read before it stopped and
drops unknown friend ids. Storing that would persist an altered graph without saying so.
`--replace` exists because `replaceWith` drops everything the store held.

Exit codes 2 (usage or a bad argument) and 4 (a store error) match the other tools, so scripts can
branch on them; 3 is specific to this tool and marks a users file with problems. A shell runs many commands in one process
and can return only one code, so it returns 1 when any command failed, and each failed line names
its reason on stderr.

### Alternatives considered

- A line-editing or REPL library. Ruled out by the rule that the engine and tools use only the
  standard library and the operating system; `std::getline` is enough for a small command set.
- A query language with a parser. Out of scope and listed under Limits; a short command list with
  arguments covers the graph queries the engine has.
- A store-first form, `graphstore <store> <command>`. A store named like a command would be
  ambiguous.
- Printing a line before the store call returns, then a second line on failure. A kill between
  the two would leave a printed change that never became durable.
- Pre-checking every store rule in the tool. It duplicates the store's checks and can disagree
  with them.
- A Qt GUI as the demo. Dropped; the shell runs the same code the tests run and can be killed
  with `kill -9` in front of an audience.

### Interview questions

1. **What does a printed `added` line promise, and what makes the promise hold?**
   That the change is durable. The line is printed only after `DurableNetwork` returned Ok, which
   happens after the log record is synced, and stdout is flushed after every command, so a kill
   cannot leave a promised change unprinted or an unconfirmed one printed.
2. **Why does `user 9` on a store of nine users exit 2 rather than print an empty answer?**
   The tool checks every id against `numUsers` first. The `Network` queries answer an unknown id
   with an empty result, which would look like a real "no answer".
3. **Why is a users file with one bad friend id refused whole?**
   `readUsers` drops the unknown id and keeps going, so the loaded graph would differ from the
   file. Refusing it and printing every `<file>:<line>:` problem keeps the store exactly as it was.
4. **What happens when two `graphstore` processes open the same store?**
   The store takes an exclusive `flock` on `<store>.lock`. The second open fails with "the store
   is open in another handle or process" and the tool exits 4. The lock dies with the process, so
   `kill -9` leaves no stale lock.
5. **Why are the commands in a library and not in `main.cpp`?**
   So tests can call `runCommand` with string streams and compare answers with the `Network`
   methods on many seeds, which is fast and shows the failing input. `main.cpp` is left with argv
   parsing and opening the store, which the shell smokes cover.

### Exercises

1. **Goal:** add a command `degree <id>` that prints `degree id=<id> friends=<n>` and test it
   against `getFriends().size()` on `tests/data/small_users.txt`.
   **Files:** `tools/cli/commands.cpp` and a test file of your own in `tests/cli_tools`, suite
   `CliCommands`.
   **Check:** `cmake --build build -j2 && build/tests/cli_tools/graphstore_cli_tests --gtest_filter='CliCommands.*'`
   Done when every `CliCommands` test passes.
2. **Goal:** make the shell answer `help path` with only the usage line of `path`, and add a test
   that checks it.
   **Files:** `tools/cli/commands.cpp` and a test file of your own, suite `CliCommands`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M_001_S3_sxcl_shellKeepsGoing --output-on-failure`
   Done when the shell smoke and your test pass.
3. **Goal:** extend the kill -9 smoke so the shell also removes a friendship before the kill, and
   check that the removal survives.
   **Files:** a copy of the `M_001_S4_sxcl_shellKill9` script in a test of your own in
   `tests/cli_tools/CMakeLists.txt`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M_001_S4_sxcl_shellKill9 --output-on-failure`
   Done when the smoke passes.

## Part 2: The benchmark suite and its method

### How it works here

`tools/bench/bench_suite.sh` runs seven steps and writes each step's stdout to its own file in the
outdir: `cli_load_time.sh` (load), `tools/lookup/lookup_time.sh` (lookup time),
`tools/lookup/read_threads_time.sh` (read speed), `tools/crash/recovery_time.sh` (harness
recovery), `cli_recovery_time.sh` (recovery of the loaded store), and `graph_time.sh` twice (graph
queries on the large set and on a small set). After each step it appends
`step <name> exit=<code>` to `m6-suite.txt` and stops at the first failure.

Every script prints an `args` line, the machine lines (`uname -srm`, then `sysctl` and `sw_vers`
on macOS, `nproc` elsewhere) and the program's info lines (compiler, build type, sanitizers,
NDEBUG) before any result. Each refuses a workdir that is not empty, because it never deletes
anything. Every size is a required flag, so the command line in
[docs/measurements.md](../measurements.md) states every parameter.

`graphstore_graph_bench` (`tools/bench/graph_bench.cpp`) stores the generated graph with
`DurableNetwork::replaceWith`, closes it, times a fresh open, then times each query call with
`std::chrono::steady_clock`: shortest path on seeded pairs, `groups`, and on a second count
`suggestFriends` and `distanceUser`. It prints, per kind, n, min, the lower-middle median, p99,
max and total in nanoseconds, all in integer arithmetic, and a hash of every answer.

`cli_recovery_time.sh` loads the store with `graphstore load`, feeds a `graphstore shell` through
a named pipe, waits until the shell has printed one `added` line per change, kills it with
`kill -9`, waits for it, and runs `graphstore stats` and `graphstore verify`. The `open` line of
that `stats` gives the reopen time and the log records replayed.

The milestone 6 numbers come from one run of the suite on a Release build, with the raw files
copied unedited into `docs/measurements/`.

### Why this way

The lookup, read-thread and harness recovery scripts each have a set method and locked smokes that
pin their output, so the suite calls them as they are. The scripts in `tools/bench` cover the rest:
the load through the tool, recovery of a large store and graph queries.

Running the real programs measures what a user runs: the same binaries, files and syncs. Printing
the arguments, machine and build next to each value makes every number traceable to a command, and
the docs checks hold the documents to that: each multi-digit number in the milestone 6 sections of
the measurements must appear in a named raw file.

Suggestions and distance run one search per user, so on the large set a single call would take far
longer than the rest of the suite. They are timed on a small set, and the large set times the
queries whose cost grows linearly.

The store checkpoints when its log reaches `checkpointRecords` (4096,
`src/storage/durable_store.h`), so `cli_recovery_time.sh` confirms at most 4096 changes and every one
is still in the log for the reopen to replay.

### Alternatives considered

- Google Benchmark or another benchmark library. Third-party code, against the standard-library
  rule, and it would need an install.
- Extending `graphstore_lookup` with graph modes. Its argument parser takes a fixed argument list
  and locked smokes pin its output.
- Timing graph queries through the CLI, one process per query. Process start, store open and
  printing would dominate the time of a short query.
- A fixed dataset file in the repo. A seeded generator gives the same graph from a few bytes and
  lets a smoke run the same suite at tiny sizes.
- Several runs with averages. Not done; the measurements are single runs, and the docs say so.

### Interview questions

1. **Why does every raw file start with an `args` line?**
   So a number can be traced to the exact command that produced it, and the docs checks can
   compare that line with the documented command.
2. **What does the suite do when a step fails?**
   It records `step <name> exit=<code>` in `m6-suite.txt`, names the step on stderr, runs no
   later step and exits 1. The fix is a fresh whole-suite run, never an edited file.
3. **Why are suggestions and distance not timed on the large store?**
   Each call runs one breadth-first search per user, so its cost grows with users times
   friendships. The source of `src/graph` is locked, so the algorithm stays; the bench times those
   kinds on a smaller store instead.
4. **How is p99 computed?**
   On the sorted per-call times, as the value at the nearest-rank index, in integer arithmetic, the
   same rule `graphstore_lookup` uses. The median is the lower middle value.
5. **Is the OS file cache cold during the measurements?**
   No. Dropping it needs root, so it is warm from each step's own load, and a pool miss need not
   reach the drive. The docs state this beside the numbers.

### Exercises

1. **Goal:** make `graph_time.sh` refuse a seed with more than ten digits, and add a smoke that
   checks the refusal creates no workdir.
   **Files:** `tools/bench/graph_time.sh` and a smoke of your own in
   `tests/bench_tools/CMakeLists.txt`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M_002_S6_sxcl_badArgsRefused --output-on-failure`
   Done when the smoke passes.
2. **Goal:** add a `query kind=neighbours` line to `graphstore_graph_bench` that times `friendsOf`
   through the index on the seeded ids.
   **Files:** `tools/bench/graph_bench.cpp`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M_002_S1_sxcl_graphTimeSmoke --output-on-failure`
   Done when the smoke passes with your new line counted.
3. **Goal:** run the suite at tiny sizes into a fresh outdir and confirm every step file starts
   with its `args` line.
   **Files:** none; read the outdir the smoke leaves under `build/tests/bench_tools`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M_002_S2_sxcl_benchSuiteTiny --output-on-failure`
   Done when the smoke passes and you can name the step behind each file.

## Part 3: Reading the numbers

### How it works here

The milestone 6 summary table in [docs/measurements.md](../measurements.md)
(`## Summary, milestone 6`) lists each headline
value with the raw file, the line and the key it is copied from. The sections above it hold the
full tables.

Lookup time compares the index path with the scan path on the same store and the same sample. An
index lookup descends a B+ tree in `<store>.idx` and reads a few pages; a scan reads record pages
until it finds the answer, so its time grows with the store. The `data_reads` and `index_reads`
columns show the page reads behind each time.

Read speed runs one mix of lookups with 1, 2, 4 and 8 threads on one store. The Mac has four
performance cores and four efficiency cores, so the step from 4 to 8 threads moves work onto the
slower cores, and the machine is shared.

Recovery is measured twice. The harness store is small and its log holds 4096 records, so it
shows the cost of a long log. The loaded store is large and its log holds the changes the shell
confirmed, so it shows what a reopen of a large store costs: `open_us` covers the whole
`DurableNetwork::open`, replay plus reading every record into the `Network`.

Graph queries: shortest path and groups are timed on the loaded store, suggestions and distance on
the small one.

### Why this way

The README states measured digits only in its generated numbers block, which
`tools/docs/readme_numbers.sh` copies from the raw files and a ctest checks against them, so each
value still comes from one place with its source line. The summary table names the line and key
of every value, so a reader can check a number against the raw file in seconds.

Two recovery runs answer two questions: how log length costs (the harness, the same method as
milestones 3 and 4) and how store size costs (the loaded store, a real `kill -9` of the demo
program).

The tables quote raw values only. Ratios and speedups are left to the reader, because a computed
ratio is a new number that no raw file holds.

### Alternatives considered

- Typing the numbers into the README by hand. Rejected: a hand-copied value can drift from its
  raw file, so the README holds only the block that `tools/docs/readme_numbers.sh` generates.
- Reporting only medians. The tables also give min, p99 and max, since a median hides the tail
  that an index or a second thread changes most.
- An index on friends-of-friends to make suggestions fast. It would change `src/graph` and add a
  structure to keep in sync on every write; it is outside this milestone.
- Measuring recovery by killing the process at a random moment. The kill -9 loops already do that
  for correctness; a timed reopen needs a known log length, so the script kills after a fixed
  number of confirmed changes.

### Interview questions

1. **Why is a scan lookup slower than an index lookup, and when could it be faster?**
   A scan reads record pages in file order until it finds the answer; an index lookup reads one
   root-to-leaf path. On a store of a few pages a scan can win, since it skips the tree descent.
2. **Read speed rose to 4 threads. What would you check before calling the 8 thread result
   contention?**
   The core mix (four performance and four efficiency cores), other load on the shared Mac, and
   per-lookup times. A single run cannot separate those causes.
3. **What does the loaded-store recovery time include?**
   The whole `DurableNetwork::open` in the `stats` process after the kill: opening the files,
   replaying the log records, checking the index and loading every user into the `Network`.
4. **Why do suggestions cost so much more than a shortest path?**
   A suggestion runs a shortest path to every user, then scores the users at distance two. That is
   one breadth-first search per user, not a single search.
5. **How would you make suggestions fast?**
   Run one breadth-first search from the user to depth two, counting mutual friends on the way,
   which takes one search, not one per user. It needs a change to `src/graph`, with the graph property tests
   as the oracle.

### Exercises

1. **Goal:** write a test that runs `graph_time.sh` twice with the same seed and checks the hash
   of every kind is equal, for one seed of your choice.
   **Files:** a smoke of your own in `tests/bench_tools/CMakeLists.txt`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R M_002_S8_sxcl_seededRepeatable --output-on-failure`
   Done when the smoke passes.
2. **Goal:** write a test that, for every user in `tests/data/small_users.txt`, runs `suggest` and
   then `path` to each suggested id, and checks that every such path has two hops. It shows that
   every suggestion sits exactly two steps away, which is what lets the depth-two version in
   exercise 3 replace a search over all users. Skip users whose suggest line ends in `ids=none`.
   **Files:** a test file of your own in `tests/cli_tools`, suite `CliCommands`.
   **Check:** `cmake --build build -j2 && build/tests/cli_tools/graphstore_cli_tests --gtest_filter='CliCommands.*'`
   Done when every `CliCommands` test passes.
3. **Goal:** add a property test that a depth-two `suggestFriends` you write gives the same ids and
   score as `Network::suggestFriends` on random graphs.
   **Files:** a test file of your own in `tests/cli_tools`, suite `CliProperty`.
   **Check:** `cmake --build build -j2 && build/tests/cli_tools/graphstore_cli_tests --gtest_filter='CliProperty.*'`
   Done when every `CliProperty` test passes.
