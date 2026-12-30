#!/bin/sh
# Runs a leader and a follower graphstore_server, writes through the leader
# with graphstore_loadgen writer and kills one of the two servers with kill -9
# at a seeded moment in every round. After the restart and the follower's
# catch-up it checks that every write the writer saw acknowledged is in the
# leader store and that the follower store answers every user and friends
# line as the leader store does.
#
# Usage: sh tools/server/repl_kill9_loop.sh <build-dir> <workdir>
#          --kill leader|follower --rounds R --seed S --writers W --users U
#          --friendships F
#   <build-dir>  a build tree holding tools/cli/graphstore and
#                tools/server/graphstore_server, graphstore_client and
#                graphstore_loadgen
#   <workdir>    created when missing; an existing one must be empty
#   W            writer connections, 1 to 61
# Each round: both servers start (the leader on the port it got in round 1),
# the writer starts, the chosen server is killed after the seeded delay and
# started again, the leader is stopped with SIGTERM so the writer ends
# cleanly and started again, the loop waits until the follower's role line
# shows applied_lsn equal to the leader's next_lsn minus 1, reads the
# follower's snapshots count and stops both. Prints an args line, the program
# info lines, one 'round <r>/<R> killed=<role> delay=<d>s acked=<a>
# missing=<m> diverged=<v> snapshots=<s>' line per round, with acked and
# missing counted over every round so far and diverged the user and friends
# lines on which the two stores differ, and a 'SUMMARY rounds=<R>
# missing=<m> diverged=<sum> snapshots=<sum>' line. Paths are printed as
# given. Exit 0 when every round had missing=0 and diverged=0, 1 at the first
# failed round, 2 on a usage error or a non-empty workdir.

set -u

me=repl_kill9_loop.sh
usage() {
  echo "usage: $me <build-dir> <workdir> --kill leader|follower --rounds R --seed S" \
    "--writers W --users U --friendships F" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -ne 14 ]; then
  usage
fi
build=$1
workdir=$2
echo_args="args $*"
shift 2
target=; rounds=; seed=; writers=; users=; friendships=
while [ "$#" -ge 2 ]; do
  case $1 in
    --kill)
      [ -z "$target" ] || usage
      case $2 in leader | follower) target=$2 ;; *) usage ;; esac
      ;;
    --rounds) whole "$2" && [ -z "$rounds" ] || usage; rounds=$2 ;;
    --seed) whole "$2" && [ -z "$seed" ] || usage; seed=$2 ;;
    --writers) whole "$2" && [ -z "$writers" ] || usage; writers=$2 ;;
    --users) whole "$2" && [ -z "$users" ] || usage; users=$2 ;;
    --friendships) whole "$2" && [ -z "$friendships" ] || usage; friendships=$2 ;;
    *) usage ;;
  esac
  shift 2
done
[ -n "$target" ] || usage
[ "$rounds" != 0 ] && [ "${#rounds}" -le 9 ] || usage
[ "${#seed}" -le 9 ] || usage
[ "$writers" != 0 ] && [ "${#writers}" -le 2 ] && [ "$writers" -le 61 ] || usage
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
client=$build/tools/server/graphstore_client
loadgen=$build/tools/server/graphstore_loadgen
verify=$(dirname -- "$0")/net_kill9_verify.sh
leader=$workdir/leader.gsdb
follower=$workdir/follower.gsdb

echo "$echo_args"
"$server" info || exit 1
"$gs" generate "$workdir/users.txt" --users "$users" --friendships "$friendships" \
  --seed "$seed" > "$workdir/generate.out" || exit 1
"$gs" load "$leader" "$workdir/users.txt" > "$workdir/load-leader.out" || exit 1
# Any valid users file makes a follower store; its first subscribe replaces
# the content with a snapshot of the leader.
"$gs" load "$follower" "$workdir/users.txt" > "$workdir/load-follower.out" || exit 1

# post: a FAIL line for round $r with the reason, both servers killed, exit 1
fail_round() {
  echo "FAIL round $r/$rounds: $1"
  kill -9 "$lpid" "$fpid" 2> /dev/null
  exit 1
}

# post: $1 started in the background with the remaining arguments, its pid in
#       spid and its port in sport once its listening line is out; fails the
#       round after 60 seconds without one
start_server() {
  out=$1
  shift
  "$server" "$@" > "$out.out" 2> "$out.err" &
  spid=$!
  sport=
  i=0
  while [ "$i" -lt 600 ]; do
    sport=$(sed -n 's/^listening host=[0-9.]* port=\([0-9][0-9]*\) .*/\1/p' "$out.out")
    [ -n "$sport" ] && return 0
    kill -0 "$spid" 2> /dev/null || break
    sleep 0.1
    i=$((i + 1))
  done
  cat "$out.err"
  fail_round "$out printed no listening line"
}

# post: field $2 of the role line of the server on port $1, empty on failure
role_field() {
  "$client" --port "$1" role 2> /dev/null | tr ' ' '\n' | sed -n "s/^$2=//p"
}

# post: the user and friends answers of every user of store $1 on stdout,
#       with the lookup time masked
answers() {
  n=$("$gs" stats "$1" | sed -n 's/^stats users=\([0-9]*\) .*/\1/p')
  awk -v n="$n" 'BEGIN { for (i = 0; i < n; i++) printf "user %d\nfriends %d\n", i, i }' \
    | "$gs" shell "$1" | sed -E 's/lookup_ns=[0-9]+/lookup_ns=T/'
}

lport=0
lpid=
fpid=
total_snapshots=0
total_diverged=0
set --
last=
r=1
while [ "$r" -le "$rounds" ]; do
  delay=$(awk -v s="$seed" -v r="$r" 'BEGIN { srand(s + r); printf "%.3f", 0.2 + rand() * 0.8 }')
  start_server "$workdir/leader-$r" "$leader" --leader --port "$lport"
  lpid=$spid
  lport=$sport
  start_server "$workdir/follower-$r" "$follower" --follow-host 127.0.0.1 --follow-port "$lport"
  fpid=$spid
  fport=$sport
  "$loadgen" writer --port "$lport" --clients "$writers" --seed $((seed + r)) \
    --ack-log "$workdir/acks-$r.txt" > "$workdir/writer-$r.out" 2> "$workdir/writer-$r.err" &
  wpid=$!
  sleep "$delay"
  if [ "$target" = leader ]; then
    kill -9 "$lpid"
    wait "$lpid"
    status=$?
  else
    kill -9 "$fpid"
    wait "$fpid"
    status=$?
    start_server "$workdir/follower-$r-restart" "$follower" --follow-host 127.0.0.1 \
      --follow-port "$lport"
    fpid=$spid
    fport=$sport
    # A graceful stop of the leader ends the writer between requests, so no
    # ack line is cut; the leader comes back on its port below.
    kill -TERM "$lpid"
    wait "$lpid"
  fi
  [ "$status" -eq 137 ] || fail_round "killed $target exit status $status, expected 137"
  i=0
  while [ "$i" -lt 600 ] && kill -0 "$wpid" 2> /dev/null; do
    sleep 0.1
    i=$((i + 1))
  done
  if kill -0 "$wpid" 2> /dev/null; then
    kill -9 "$wpid"
    wait "$wpid"
    fail_round "the writer was still running 60 seconds after the leader went away"
  fi
  wait "$wpid"
  if grep -q '^writer error' "$workdir/writer-$r.err"; then
    cat "$workdir/writer-$r.err"
    fail_round "the writer saw a refused write"
  fi
  [ -f "$workdir/acks-$r.txt" ] || fail_round "the writer wrote no ack log"
  set -- "$@" "$workdir/acks-$r.txt"
  start_server "$workdir/leader-$r-restart" "$leader" --leader --port "$lport"
  lpid=$spid
  i=0
  while :; do
    next=$(role_field "$lport" next_lsn)
    applied=$(role_field "$fport" applied_lsn)
    connected=$(role_field "$fport" connected)
    if [ -n "$next" ] && [ -n "$applied" ] && [ "$connected" = yes ] &&
      [ "$applied" -eq $((next - 1)) ]; then
      break
    fi
    i=$((i + 1))
    [ "$i" -le 600 ] || fail_round "the follower did not catch up in 60 seconds (applied_lsn=$applied next_lsn=$next)"
    sleep 0.1
  done
  snapshots=$(role_field "$fport" snapshots)
  kill -TERM "$fpid" "$lpid"
  wait "$fpid"
  wait "$lpid"
  if grep -q ThreadSanitizer "$workdir"/leader-"$r"*.err "$workdir"/follower-"$r"*.err; then
    fail_round "a server stderr holds a ThreadSanitizer report"
  fi
  line=$(sh "$verify" "$gs" "$leader" "$@")
  vrc=$?
  missing=$(printf '%s\n' "$line" | sed -n 's/.* missing=\([0-9]*\) .*/\1/p')
  acked=$(printf '%s\n' "$line" | sed -n 's/^acked_users=\([0-9]*\) acked_friendships=\([0-9]*\) .*/\1 \2/p' |
    awk '{ print $1 + $2 }')
  answers "$leader" > "$workdir/leader-$r.answers"
  answers "$follower" > "$workdir/follower-$r.answers"
  diverged=$(diff "$workdir/leader-$r.answers" "$workdir/follower-$r.answers" | grep -c '^[<>]')
  echo "round $r/$rounds killed=$target delay=${delay}s acked=${acked:-?} missing=${missing:-?} diverged=$diverged snapshots=${snapshots:-?}"
  [ "$vrc" -eq 0 ] || fail_round "an acknowledged write is missing: $line"
  [ "$diverged" -eq 0 ] || fail_round "the follower differs from the leader on $diverged lines"
  total_snapshots=$((total_snapshots + snapshots))
  total_diverged=$((total_diverged + diverged))
  last=$missing
  r=$((r + 1))
done
echo "SUMMARY rounds=$rounds missing=$last diverged=$total_diverged snapshots=$total_snapshots"
