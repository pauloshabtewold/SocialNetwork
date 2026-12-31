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
- `load` on a path with no store reads its users file before it opens the store, so a load
  refused for its arguments or its file creates no file there, and two loads racing on one new
  path never remove each other's files: one stores the file, the other fails at the lock. A
  refused load removes a `<store>.lock` it created only while it holds that lock and no data file,
  log or index is beside it. A store error after the store was created (a failed write) leaves
  that empty store.
- Only `load` opens with `DurableOptions::createIfMissing` true. Every other command and `shell`
  open without create, after the existence check that gives the friendly messages, so a store
  removed between the check and the open gets the same no-store line and exit 4 and is never
  recreated empty.
- `begin`, `commit` and `rollback` in the shell group the `add-user`, `add-friend` and
  `remove-friend` lines between them into one transaction. Inside it those lines print
  `queued add-user id=<id>`, `queued add-friend a=<a> b=<b>` or `queued remove-friend a=<a> b=<b>`
  and change nothing yet; `commit` prints `committed changes=<n>` once every change is durable and
  `rollback` prints `rolled back changes=<n>`. A refused change is not queued and gets the message
  and code the direct command gives. `begin` with a transaction open and `commit` or `rollback`
  with none exit 2. A commit after another change was committed since `begin` fails with the
  `Conflict` message and exit 4, writing nothing. The end of input rolls an open transaction back
  and prints its `rolled back` line on stderr. The state lives in `txn_shell.h`, not in `Session`,
  so the server gives each connection its own.
- A store with `<store>.replica` beside it is a read-only follower store, written by its leader
  through `graphstore_server --follow-host`. `add-user`, `add-friend`, `remove-friend`, `load` and
  the shell's `begin` on it are refused with `<command>: refused: <store>.replica marks a
  read-only follower store; write through the leader`, in the argv form (exit 2) and in the
  shell (an `error <command>:` line) alike; reads and `checkpoint` run. `graphstore_server`
  refuses to start on such a store without `--follow-host`, so removing the marker is the one way
  to promote a follower.
- Every user id is checked against `numUsers` before a query, because the `Network` queries
  answer an unknown id with an empty result and the tool would print `none` for a typo.
