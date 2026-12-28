# tools/cli

The `graphstore` program: one-shot commands and a shell over `DurableNetwork`.

## Invariants

- One process holds a store at a time. `DurableStore::open` locks `<store>.lock`, and a
  shell keeps that lock until it exits, so scripts run store commands one after another.
- A printed `added` or `removed` line means the change is durable: print only after
  `DurableNetwork` returns Ok, and flush stdout after every command. Kill tests count on
  those lines.
- A users file that `Network::readUsers` complains about is refused whole, with every
  diagnostic on stderr. Loading what it managed to read would store a different graph.

## Decisions

- A shell session with a failed command exits with one shared code. A process returns a
  single status, so the class of each failure is read from its stderr line.
- Exit codes: 0 done, 1 a shell session with a failed command, 2 usage or a bad argument, 3 a
  users file with problems, 4 a store error.
- Only `load` creates a store. `shell` or any other command on a path where no data file, log or
  index exists prints `<store>: no store at this path; only load creates a store` and exits 4,
  before any file is opened, so a mistyped store path is an error rather than a new empty store.
- A store whose data file is gone while its log or index remains is refused the same way, with
  `<store>: the data file is missing but <store>.wal or <store>.idx remains` and exit 4.
  `DurableNetwork::open` reports a lost data file only when the log holds records, and would
  otherwise write a new empty one.
- `load` on a path with no store reads its users file before it opens the store, so a load
  refused for its arguments or its file creates no file there, and two loads racing on one new
  path never remove each other's files: one stores the file, the other fails at the lock. A
  refused load removes a `<store>.lock` it created only while it holds that lock and no data file,
  log or index is beside it. A store error after the store was created (a failed write) leaves
  that empty store.
- The existence check runs before `DurableNetwork::open`, which still creates a missing store, so
  a store removed between the two is recreated empty; closing that window needs a no-create open
  in the engine.
- Every user id is checked against `numUsers` before a query, because the `Network` queries
  answer an unknown id with an empty result and the tool would print `none` for a typo.
