#!/bin/sh
# The milestone 9 checks on real programs: graphstore shell, graphstore
# friends and graphstore_server on a path with no store, then the idle
# timeout of graphstore_server at --max-connections 1.
#
# Usage: sh tools/server/m9_check.sh <build-dir> <workdir>
#   <build-dir>  a build tree holding tools/cli/graphstore and
#                tools/server/graphstore_server and graphstore_client
#   <workdir>    created when missing; an existing one must be empty
# Prints an args line; for each program on the missing path a
# '<program> exit=<code> files=<entries or none>' line; then
# 'idle timeout_s=2 closed_after_ms=<measured>' and 'slot_reused=<yes|no>'.
# closed_after_ms is the time, from POSIX time -p (10 ms steps), from the
# start of an idle client that holds the only slot until a second client is
# served, so it is the 2 s idle wait plus the client start and at most one
# 50 ms retry. Paths are printed as given. Exit 0 when every result is
# the expected one, 1 otherwise, 2 on a usage error or a non-empty workdir.

set -u

me=m9_check.sh
if [ "$#" -ne 2 ]; then
  echo "usage: $me <build-dir> <workdir>" >&2
  exit 2
fi
build=$1
workdir=$2
echo "args $*"
G=$build/tools/cli/graphstore
SV=$build/tools/server/graphstore_server
CL=$build/tools/server/graphstore_client
for p in "$G" "$SV" "$CL"; do
  [ -x "$p" ] || { echo "$me: $p is not an executable" >&2; exit 2; }
done
mkdir -p "$workdir" || exit 2
[ -z "$(ls -A "$workdir")" ] || { echo "$me: $workdir is not empty" >&2; exit 2; }

status=0
fail() {
  echo "FAIL $1"
  status=1
}

# post: the entries of the missing-store dir joined by commas, or none
files() {
  list=$(ls -A "$workdir/missing" | tr '\n' ',' | sed 's/,$//')
  echo "${list:-none}"
}

mkdir -p "$workdir/missing" || exit 2
missing=$workdir/missing/store.gsdb
"$G" shell "$missing" < /dev/null > /dev/null 2> "$workdir/err"
rc=$?
echo "graphstore_shell exit=$rc files=$(files)"
[ "$rc" -eq 4 ] && [ "$(files)" = none ] || fail "graphstore shell on a missing store"
"$G" friends "$missing" 0 > /dev/null 2> "$workdir/err"
rc=$?
echo "graphstore_friends exit=$rc files=$(files)"
[ "$rc" -eq 4 ] && [ "$(files)" = none ] || fail "graphstore friends on a missing store"
"$SV" "$missing" > /dev/null 2> "$workdir/err"
rc=$?
echo "graphstore_server exit=$rc files=$(files)"
[ "$rc" -eq 4 ] && [ "$(files)" = none ] || fail "graphstore_server on a missing store"

store=$workdir/store.gsdb
users=$workdir/users.txt
"$G" generate "$users" --users 10 --friendships 20 --seed 9 > /dev/null || exit 1
"$G" load "$store" "$users" > /dev/null || exit 1
"$SV" "$store" --idle-timeout 2 --max-connections 1 > "$workdir/server.out" \
  2> "$workdir/server.err" &
server=$!
tries=0
while ! grep -q '^listening ' "$workdir/server.out" 2> /dev/null; do
  tries=$((tries + 1))
  if [ "$tries" -gt 600 ] || ! kill -0 "$server" 2> /dev/null; then
    echo "FAIL no listening line: $(cat "$workdir/server.err")"
    kill "$server" 2> /dev/null
    exit 1
  fi
  sleep 0.1
done
port=$(sed -n 's/^listening host=[^ ]* port=\([0-9]*\) .*/\1/p' "$workdir/server.out")

# Timed as one script from the start of the idle client to the first probe
# served after it: the idle client connects and then sends nothing while its
# stdin, a pipe from sleep, stays open past the timeout. A probe sent before
# the idle client is connected would take the only slot and turn the idle
# client away, so the first probe waits half a second. The script exits 3
# when the idle client never held the slot and 1 when no probe was served.
{ time -p sh -c '
  sleep 8 | "$1" --port "$2" > /dev/null 2>&1 &
  sleep 0.5
  n=0
  until "$1" --port "$2" stats > /dev/null 2>&1; [ "$?" -eq 5 ]; do
    n=$((n + 1))
    [ "$n" -le 100 ] || exit 3
    sleep 0.05
  done
  n=0
  until "$1" --port "$2" stats > /dev/null 2>&1; do
    n=$((n + 1))
    [ "$n" -le 400 ] || exit 1
    sleep 0.05
  done
' sh "$CL" "$port"; } 2> "$workdir/time.txt"
served=$?
[ "$served" -ne 3 ] || fail "the idle client never held the only slot"
real=$(sed -n 's/^real \([0-9]*\)\.\([0-9]*\).*/\1 \2/p' "$workdir/time.txt")
secs=${real% *}
frac=${real#* }00
frac=$(echo "$frac" | cut -c1-3)
ms=$((secs * 1000 + $(echo "$frac" | sed 's/^0*//;s/^$/0/')))
echo "idle timeout_s=2 closed_after_ms=$ms"
if [ "$served" -eq 0 ]; then
  echo "slot_reused=yes"
else
  echo "slot_reused=no"
  fail "no request was served after the idle close"
fi
[ "$ms" -ge 2000 ] || fail "the idle client was closed after $ms ms, before its 2 s timeout"

kill -TERM "$server"
wait "$server"
exit "$status"
