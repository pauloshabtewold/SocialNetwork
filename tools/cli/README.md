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
- Only `load` creates a store. Any other one-shot command on a path where no data file, log or
  index exists prints `<store>: no store at this path; only load creates a store` and exits 4,
  before any file is opened, so a mistyped store path is an error rather than a new empty store.
  A `load` that fails on such a path removes every store file it created (data file, log, index,
  lock and temporary files). `shell` on a missing path still creates an empty store.
- Every user id is checked against `numUsers` before a query, because the `Network` queries
  answer an unknown id with an empty result and the tool would print `none` for a typo.
