# Security policy

## Supported branch

Only `main` is supported. Fixes land on `main`, and there are no release branches.

## Reporting a vulnerability

Please report security problems privately through GitHub private vulnerability reporting:
open the repository's Security tab and choose "Report a vulnerability". Please don't open a
public issue, pull request or discussion for a security problem.

## Scope

GraphStore is a learning project built to study storage engines and C++. It is not meant to
hold production or sensitive data. It has no network service, so the parts most worth a report
are the file loaders (`readUsers`, `readPosts`) and, once they exist, the on-disk page and log
formats.
