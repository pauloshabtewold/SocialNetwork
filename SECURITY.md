# Security policy

## Supported branch

Only `main` is supported. Fixes land on `main`, and there are no release branches.

## Reporting a vulnerability

Please report security problems privately through GitHub private vulnerability reporting:
open the repository's Security tab and choose "Report a vulnerability". Please don't open a
public issue, pull request or discussion for a security problem.

## Scope

GraphStore is a learning project built to study storage engines and C++. It is not meant to
hold production or sensitive data. The parts most worth a report are the file loaders
(`readUsers`, `readPosts`), the on-disk page and log formats, and `graphstore_server`: its
protocol, its token authentication and its TLS transport.

- `graphstore_server` listens on the loopback address unless `--host` names another. Without
  `--token-file` it serves its whole store, every command except `load` and, with `--leader`, the
  replication stream to every client that can connect.
- With `--token-file`, the first request of every connection must be `auth <token>`, compared in
  constant time; a wrong or missing token gets one `auth: refused` frame and a close
  (`graphstore_client` without `--token-file` stops at the `auth=token` greeting and sends
  nothing). A leader
  started with a token serves `repl-follow` only after that auth line. Failed attempts are not
  rate limited.
- Connection slots (`--max-connections`, default 64, at most 4096) are not reserved for clients
  that hold the token. A peer without it holds a slot until the TLS handshake, magic, greeting and
  auth line are done or one `--idle-timeout` from the accept has passed, however it spaces its
  bytes; a client that stops reading a response holds its slot until it has taken no byte for one
  idle timeout. Enough peers that keep reconnecting can still fill every slot, so other clients get
  the busy answer; with `--idle-timeout 0` none of these waits is bounded.
- The token is read from a file only, never from the command line, and is never printed. The
  file must be a regular file with no permission bit for group or others (`chmod 600`), and its
  first line must hold 16 to 1024 printable non-space ASCII bytes.
- The programs refuse to send or accept a token over plaintext unless `--allow-plaintext-auth` is
  given.
- TLS (version 1.3 only) exists only in the opt-in build configured with `-DGRAPHSTORE_TLS=ON`;
  the default build has none. A client verifies the server's certificate against the CA file it
  is given and the IPv4 address it dialed.
