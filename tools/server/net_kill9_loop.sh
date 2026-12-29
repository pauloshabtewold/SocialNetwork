#!/bin/sh
# Kills graphstore_server with kill -9 at a seeded moment in every round
# while graphstore_loadgen writer writes through it, then checks with the
# graphstore CLI that every change the writer saw acknowledged survived. The
# server answers only after the store synced the change, so an acknowledged
# write must be in the store after any kill.
#
# Usage: sh tools/server/net_kill9_loop.sh <build-dir> <workdir>
#          --rounds R --seed S --writers W --users U --friendships F
#   <build-dir>  a build tree holding tools/cli/graphstore and
#                tools/server/graphstore_server and graphstore_loadgen
#   <workdir>    created when missing; an existing one must be empty
#   W            writer connections, 1 to 63
# Prints an args line, the server info lines, the graphstore load line, one
# 'round <r>/<R> delay=<d>s writers=<W> acked_users=<n> acked_friendships=<m>
# missing=<k> users=<u> index=<ok|bad>' line per round, counted over every
# round so far, and a SUMMARY line. Paths are printed as given. Exit 0 when
# every round had missing=0 and index=ok, 1 at the first failed round, 2 on a
# usage error or a non-empty workdir.

set -u

me=net_kill9_loop.sh
usage() {
  echo "usage: $me <build-dir> <workdir> --rounds R --seed S --writers W --users U" \
    "--friendships F" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -ne 12 ]; then
  usage
fi
build=$1
workdir=$2
echo_args="args $*"
shift 2
rounds=; seed=; writers=; users=; friendships=
while [ "$#" -ge 2 ]; do
  whole "$2" || usage
  case $1 in
    --rounds) [ -z "$rounds" ] || usage; rounds=$2 ;;
    --seed) [ -z "$seed" ] || usage; seed=$2 ;;
    --writers) [ -z "$writers" ] || usage; writers=$2 ;;
    --users) [ -z "$users" ] || usage; users=$2 ;;
    --friendships) [ -z "$friendships" ] || usage; friendships=$2 ;;
    *) usage ;;
  esac
  shift 2
done
[ "$rounds" != 0 ] && [ "${#rounds}" -le 9 ] || usage
[ "${#seed}" -le 9 ] || usage
[ "$writers" != 0 ] && [ "${#writers}" -le 2 ] && [ "$writers" -le 63 ] || usage
[ "$users" != 0 ] && [ "${#users}" -le 9 ] || usage
[ "${#friendships}" -le 18 ] && [ "$friendships" -le $((users * (users - 1) / 2)) ] || usage

# The script never deletes anything, so a workdir holding files is refused
# rather than cleaned.
if [ -e "$workdir" ] && { [ ! -d "$workdir" ] || [ -n "$(ls -A -- "$workdir")" ]; }; then
  echo "$me: refusing non-empty workdir $workdir" >&2
  exit 2
fi
mkdir -p -- "$workdir" || exit 2

gs=$build/tools/cli/graphstore
server=$build/tools/server/graphstore_server
loadgen=$build/tools/server/graphstore_loadgen
verify=$(dirname -- "$0")/net_kill9_verify.sh
store=$workdir/store.gsdb

echo "$echo_args"
"$server" info || exit 1
"$gs" generate "$workdir/users.txt" --users "$users" --friendships "$friendships" \
  --seed "$seed" > "$workdir/generate.out" || exit 1
"$gs" load "$store" "$workdir/users.txt" || exit 1

# post: a FAIL line for round $r with the reason, then exit 1
fail_round() {
  echo "FAIL round $r/$rounds: $1"
  exit 1
}

# The ack files of every round so far, as the positional parameters, so a
# path with spaces stays one argument.
set --
last=
r=1
while [ "$r" -le "$rounds" ]; do
  # awk srand gives the same seeded delays under dash and macOS sh, which
  # have no common $RANDOM.
  delay=$(awk -v s="$seed" -v r="$r" 'BEGIN { srand(s + r); printf "%.3f", 0.2 + rand() * 0.8 }')
  "$server" "$store" --port 0 > "$workdir/server-$r.out" 2> "$workdir/server-$r.err" &
  spid=$!
  port=
  # Up to 60 seconds for the listening line: a sanitizer build starts slowly.
  i=0
  while [ "$i" -lt 600 ]; do
    port=$(sed -n 's/^listening host=[0-9.]* port=\([0-9][0-9]*\) .*/\1/p' "$workdir/server-$r.out")
    [ -n "$port" ] && break
    kill -0 "$spid" 2> /dev/null || break
    sleep 0.1
    i=$((i + 1))
  done
  if [ -z "$port" ]; then
    kill -9 "$spid" 2> /dev/null
    wait "$spid"
    cat "$workdir/server-$r.err"
    fail_round "the server printed no listening line"
  fi
  "$loadgen" writer --port "$port" --clients "$writers" --seed $((seed + r)) \
    --ack-log "$workdir/acks-$r.txt" > "$workdir/writer-$r.out" 2> "$workdir/writer-$r.err" &
  wpid=$!
  sleep "$delay"
  kill -9 "$spid"
  wait "$spid"
  status=$?
  # The writer ends once its connections fail; it is bounded so a hung
  # writer fails the round instead of the whole loop hanging.
  i=0
  while [ "$i" -lt 600 ] && kill -0 "$wpid" 2> /dev/null; do
    sleep 0.1
    i=$((i + 1))
  done
  if kill -0 "$wpid" 2> /dev/null; then
    kill -9 "$wpid"
    wait "$wpid"
    fail_round "the writer was still running 60 seconds after the kill"
  fi
  wait "$wpid"
  wstatus=$?
  if [ "$status" -ne 137 ]; then
    cat "$workdir/server-$r.err"
    fail_round "server exit status $status, expected 137 (killed by kill -9)"
  fi
  if grep -q ThreadSanitizer "$workdir/server-$r.err"; then
    cat "$workdir/server-$r.err"
    fail_round "the server stderr holds a ThreadSanitizer report"
  fi
  if grep -q '^writer error' "$workdir/writer-$r.err"; then
    cat "$workdir/writer-$r.err"
    fail_round "the writer saw a refused write"
  fi
  # A writer cut off by the kill after connecting exits 0. Any other status,
  # such as 6 when the kill landed before its connections opened, leaves the
  # round with writes unchecked, so it fails.
  if [ "$wstatus" -ne 0 ]; then
    cat "$workdir/writer-$r.err"
    fail_round "writer exit status $wstatus, expected 0"
  fi
  [ -f "$workdir/acks-$r.txt" ] || fail_round "the writer wrote no ack log"
  set -- "$@" "$workdir/acks-$r.txt"
  line=$(sh "$verify" "$gs" "$store" "$@")
  vrc=$?
  echo "round $r/$rounds delay=${delay}s writers=$writers $line"
  [ "$vrc" -eq 0 ] || exit 1
  last=$line
  r=$((r + 1))
done

# The verify line counts every round so far, so the last one holds the
# totals.
printf '%s\n' "$last" | awk -v rounds="$rounds" -v writers="$writers" '{
  for (i = 1; i <= NF; i++) {
    split($i, kv, "=")
    v[kv[1]] = kv[2]
  }
  printf "SUMMARY rounds=%d writers=%d acked_users=%d acked_friendships=%d missing=%d\n", rounds, writers, v["acked_users"], v["acked_friendships"], v["missing"]
}'
