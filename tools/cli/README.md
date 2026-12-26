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
