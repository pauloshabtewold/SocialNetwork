#!/bin/sh
# Checks a store against the ack logs graphstore_loadgen writer wrote: every
# acknowledged user exists with its name, every acknowledged friendship is in
# the friends of its first user, and graphstore verify passes. It reads the
# store through the graphstore CLI, an open path independent of the server,
# after the server process is gone.
#
# Usage: sh tools/server/net_kill9_verify.sh <graphstore> <store> <ack-file>...
#   <graphstore>  the built graphstore program
#   <ack-file>    lines 'user <id> <name>' and 'friend <a> <b>'
# Prints 'acked_users=<n> acked_friendships=<m> missing=<k> users=<u>
# index=<ok|bad>', with users from graphstore stats. Exit 0 when missing is 0
# and verify printed index=ok, 1 otherwise, 2 on a usage error.

set -u

me=net_kill9_verify.sh
if [ "$#" -lt 3 ]; then
  echo "usage: $me <graphstore> <store> <ack-file>..." >&2
  exit 2
fi
gs=$1
store=$2
shift 2
for f in "$@"; do
  if [ ! -f "$f" ]; then
    echo "$me: no ack file $f" >&2
    exit 2
  fi
done

# One shell session reads every acknowledged id, so the store is opened
# once however many changes were acknowledged. A user or friends command
# that fails prints no stdout line, so a missing user counts as missing
# below; the session's exit code and error lines are not needed. The second
# awk reads the ack files first, then the session's output on stdin after
# the phase=out operand.
awk '$1 == "user" { print "user " $2 } $1 == "friend" { print "friends " $2 }
  END { print "verify"; print "stats" }' "$@" |
  "$gs" shell "$store" 2> /dev/null |
  awk '
  phase != "out" && $1 == "user" {
    nu++
    name = $3
    for (i = 4; i <= NF; i++) name = name " " $i
    want[$2] = name
    next
  }
  phase != "out" && $1 == "friend" { nf++; fa[nf] = $2; fb[nf] = $3; next }
  phase != "out" { next }
  $1 == "user" {
    id = substr($2, 4)
    got[id] = substr($0, index($0, " name=") + 6)
    next
  }
  $1 == "friends" {
    id = substr($2, 4)
    list = $5
    sub(/^ids=/, "", list)
    friends[id] = "," list ","
    next
  }
  $0 == "verify index=ok" { index_ok = 1; next }
  $1 == "stats" { users = substr($2, 7) }
  END {
    missing = 0
    for (id in want) {
      if (!(id in got) || got[id] != want[id]) missing++
    }
    for (i = 1; i <= nf; i++) {
      if (!(fa[i] in friends) || index(friends[fa[i]], "," fb[i] ",") == 0) missing++
    }
    if (users == "") users = "none"
    printf "acked_users=%d acked_friendships=%d missing=%d users=%s index=%s\n", nu, nf, missing, users, (index_ok ? "ok" : "bad")
    if (missing == 0 && index_ok) exit 0
    exit 1
  }' "$@" phase=out -
