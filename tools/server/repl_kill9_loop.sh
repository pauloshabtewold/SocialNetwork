#!/bin/sh
# Runs a leader and a follower graphstore_server, writes through the leader
# with graphstore_loadgen writer and kills one of the two servers with kill -9
# at a seeded moment in every round, then checks what that crash left.
#
# Usage: sh tools/server/repl_kill9_loop.sh <build-dir> <workdir>
#          --kill leader|follower --rounds R --seed S --writers W --users U
#          --friendships F
#   <build-dir>  a build tree holding tools/cli/graphstore and
#                tools/server/graphstore_server, graphstore_client and
#                graphstore_loadgen
#   <workdir>    created when missing; an existing one must be empty
#   W            writer connections, 1 to 61
# Each round both servers start (the leader on the port it got in round 1)
# and the writer starts; the chosen server is killed after the seeded delay.
#
# --kill follower: the leader runs with --checkpoint-records 1000000
# (printed as an info line), far more records than one round writes, so it
# never checkpoints during a round and its log still holds every record a
# killed follower missed. The killed follower is started again against the
# same, still running leader, the writer runs on for the same delay and is
# then killed with kill -9 (it writes each ack line with one write, so no line is
# cut). The loop waits until the follower is level with that leader run:
# connected, its epoch equal to the leader's and its applied_lsn equal to the
# leader's next_lsn minus 1, on two reads in a row with the leader's next_lsn
# unchanged. It reads the restarted follower's snapshots count, which is 0
# when the leader's log still held every record the follower missed, then
# stops both with SIGTERM. diverged counts the user and friends lines on
# which the follower store differs from the leader store.
#
# --kill leader: odd rounds kill the leader under the running writer, which
# ends with the leader. Even rounds first stop the writer with kill -9 and
# wait until the follower is level with the leader (as above), then kill the
# leader, so the follower holds every record the leader shipped. In both the
# loop waits until the follower has seen the leader go (connected=no and the
# same applied_lsn on two reads a second apart), records that applied_lsn as
# follower_lsn and stops the follower. A leader started on the crashed store
# reports its next_lsn; leader_lsn is that minus 1, the last record the
# leader kept, and that leader is stopped again. follower_lsn above
# leader_lsn fails the round, and so does an even round where the two
# differ. not_in_leader counts what the follower store holds that the leader
# store lacks: a user line that differs once its friends count is masked, a
# user the leader does not have, or a friend id missing from the leader's
# friends line of that user (the writer only adds users and friendships, so
# a follower that holds a prefix of the leader's history has none). When
# follower_lsn equals leader_lsn the two stores are also compared line by
# line (check=full); otherwise only not_in_leader runs (check=containment).
# Then the leader and a new follower process start, the follower installs a
# snapshot of the new leader run (its epoch is new), the loop waits until it
# is level as above, reads its snapshots count, stops both and compares the
# stores again; diverged is the sum of both comparisons.
#
# Every round then checks that every write the writer saw acknowledged, in
# any round so far, is in the leader store. Prints an args line, the program
# info lines (with --kill follower also 'info leader_checkpoint_records=<n>'),
# one 'round <r>/<R> killed=<role> delay=<d>s acked=<a>
# missing=<m> diverged=<v> snapshots=<s>' line per round, followed for
# --kill leader by ' follower_lsn=<f> leader_lsn=<l> not_in_leader=<n>
# check=<full|containment>', with acked and missing counted over every round
# so far, and a 'SUMMARY rounds=<R> missing=<m> diverged=<sum>
# snapshots=<sum>' line. Paths are
# printed as given. Exit 0 when every round passed, 1 at the first failed
# round, 2 on a usage error or a non-empty workdir.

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
# The leader's checkpoint threshold in follower mode: a checkpoint resets the
# log, and a follower whose LSN it cut off rightly installs a snapshot, which
# would hide whether the restart caught up by streaming. Fast machines write
# several thousand records a round, above the store's default.
follower_ckpt=1000000
leader=$workdir/leader.gsdb
follower=$workdir/follower.gsdb

echo "$echo_args"
"$server" info || exit 1
leader_flags=
if [ "$target" = follower ]; then
  echo "info leader_checkpoint_records=$follower_ckpt"
  leader_flags="--checkpoint-records $follower_ckpt"
fi
"$gs" generate "$workdir/users.txt" --users "$users" --friendships "$friendships" \
  --seed "$seed" > "$workdir/generate.out" || exit 1
"$gs" load "$leader" "$workdir/users.txt" > "$workdir/load-leader.out" || exit 1
# Any valid users file makes a follower store; its first subscribe replaces
# the content with a snapshot of the leader.
"$gs" load "$follower" "$workdir/users.txt" > "$workdir/load-follower.out" || exit 1

# post: a FAIL line for round $r with the reason, every server still
#       running killed, exit 1. lpid and fpid are cleared once their process
#       is reaped, so a reused pid is never signalled
fail_round() {
  echo "FAIL round $r/$rounds: $1"
  for pid in $lpid $fpid; do
    kill -9 "$pid" 2> /dev/null
  done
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

# post: the role line of the server on port $1, empty on failure
role_line() {
  "$client" --port "$1" role 2> /dev/null
}

# post: field $2 of role line $1, empty when absent
field() {
  printf '%s\n' "$1" | tr ' ' '\n' | sed -n "s/^$2=//p"
}

# post: the user and friends answers of every user of store $1 on stdout,
#       with the lookup time masked; the round failed when stats on $1
#       names no users
answers() {
  n=$("$gs" stats "$1" | sed -n 's/^stats users=\([0-9]*\) .*/\1/p')
  # The caller sends stdout to an answer file, so the FAIL line goes to stderr.
  [ -n "$n" ] && [ "$n" -gt 0 ] || fail_round "stats failed on $1" >&2
  awk -v n="$n" 'BEGIN { for (i = 0; i < n; i++) printf "user %d\nfriends %d\n", i, i }' \
    | "$gs" shell "$1" | sed -E 's/lookup_ns=[0-9]+/lookup_ns=T/'
}

# post: the number of differing lines of answer files $1 and $2
differing() {
  diff "$1" "$2" | grep -c '^[<>]'
}

# post: the number of things follower answers $2 hold that leader answers $1
#       lack: a user line that differs once its friends count is masked, a
#       user or friends line with no leader line for that id, or a friend id
#       missing from the leader's friends line of that user
not_in_leader() {
  awk '
  function ids(line) {
    if (match(line, /ids=[0-9,]*/)) return substr(line, RSTART + 4, RLENGTH - 4)
    return ""
  }
  FNR == NR { lead[$1 " " $2] = $0; next }
  {
    key = $1 " " $2
    if (!(key in lead)) { bad++; next }
    if ($1 == "user") {
      a = $0; b = lead[key]
      gsub(/ friends=[0-9]+/, "", a); gsub(/ friends=[0-9]+/, "", b)
      if (a != b) bad++
      next
    }
    if ($1 == "friends") {
      split("", have)
      m = split(ids(lead[key]), lids, ",")
      for (i = 1; i <= m; i++) have[lids[i]] = 1
      n = split(ids($0), fids, ",")
      for (i = 1; i <= n; i++) if (!(fids[i] in have)) bad++
      next
    }
    bad++
  }
  END { print bad + 0 }' "$1" "$2"
}

# post: returns once the follower on port $1 is connected to the leader run
#       on port $2, holds its epoch and has applied_lsn equal to its next_lsn
#       minus 1 on two reads in a row with the leader's next_lsn unchanged;
#       fails the round after 60 seconds
wait_level() {
  i=0
  streak=0
  seen=
  while :; do
    lrole=$(role_line "$2")
    frole=$(role_line "$1")
    next=$(field "$lrole" next_lsn)
    applied=$(field "$frole" applied_lsn)
    if [ -n "$next" ] && [ -n "$applied" ] && [ "$(field "$frole" connected)" = yes ] &&
      [ "$(field "$frole" epoch)" = "$(field "$lrole" epoch)" ] &&
      [ "$applied" -eq $((next - 1)) ]; then
      if [ "$next" = "$seen" ]; then
        streak=$((streak + 1))
      else
        streak=1
      fi
      seen=$next
      [ "$streak" -ge 2 ] && return 0
    else
      streak=0
    fi
    i=$((i + 1))
    [ "$i" -le 200 ] ||
      fail_round "the follower did not catch up in 60 seconds (follower: $frole; leader: $lrole)"
    sleep 0.3
  done
}

# post: returns once the follower on port $1 shows connected=no and the same
#       applied_lsn on two reads a second apart, that applied_lsn in
#       held_lsn; fails the round after 60 seconds
wait_gone() {
  i=0
  seen=
  while :; do
    frole=$(role_line "$1")
    applied=$(field "$frole" applied_lsn)
    if [ "$(field "$frole" connected)" = no ] && [ -n "$applied" ]; then
      if [ "$applied" = "$seen" ]; then
        held_lsn=$applied
        return 0
      fi
      seen=$applied
    else
      seen=
    fi
    i=$((i + 1))
    [ "$i" -le 60 ] || fail_round "the follower did not see the leader go in 60 seconds ($frole)"
    sleep 1
  done
}

# post: the writer $wpid ended within 60 seconds and refused no write; its
#       ack log added to the positional parameters is up to the caller
wait_writer() {
  i=0
  while [ "$i" -lt 600 ] && kill -0 "$wpid" 2> /dev/null; do
    sleep 0.1
    i=$((i + 1))
  done
  if kill -0 "$wpid" 2> /dev/null; then
    kill -9 "$wpid"
    wait "$wpid"
    fail_round "the writer was still running 60 seconds after it was stopped"
  fi
  wait "$wpid"
  if grep -q '^writer error' "$workdir/writer-$r.err"; then
    cat "$workdir/writer-$r.err"
    fail_round "the writer saw a refused write"
  fi
  [ -f "$workdir/acks-$r.txt" ] || fail_round "the writer wrote no ack log"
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
  # leader_flags is empty or two words, so it is left unquoted to split.
  # shellcheck disable=SC2086
  start_server "$workdir/leader-$r" "$leader" --leader --port "$lport" $leader_flags
  lpid=$spid
  lport=$sport
  start_server "$workdir/follower-$r" "$follower" --follow-host 127.0.0.1 --follow-port "$lport"
  fpid=$spid
  fport=$sport
  "$loadgen" writer --port "$lport" --clients "$writers" --seed $((seed + r)) \
    --ack-log "$workdir/acks-$r.txt" > "$workdir/writer-$r.out" 2> "$workdir/writer-$r.err" &
  wpid=$!
  sleep "$delay"
  extra=
  if [ "$target" = leader ]; then
    quiesced=$((r % 2 == 0))
    if [ "$quiesced" -eq 1 ]; then
      # The writer goes first, so the leader dies with every record shipped.
      kill -9 "$wpid"
      wait_writer
      wait_level "$fport" "$lport"
    fi
    kill -9 "$lpid"
    wait "$lpid"
    status=$?
    lpid=
    [ "$status" -eq 137 ] || fail_round "killed leader exit status $status, expected 137"
    [ "$quiesced" -eq 1 ] || wait_writer
    set -- "$@" "$workdir/acks-$r.txt"
    wait_gone "$fport"
    follower_lsn=$held_lsn
    kill -TERM "$fpid"
    wait "$fpid"
    fpid=
    start_server "$workdir/leader-$r-restart" "$leader" --leader --port "$lport"
    lpid=$spid
    lrole=$(role_line "$lport")
    next=$(field "$lrole" next_lsn)
    kill -TERM "$lpid"
    wait "$lpid"
    lpid=
    [ -n "$next" ] || fail_round "the restarted leader reported no next_lsn ($lrole)"
    leader_lsn=$((next - 1))
    [ "$follower_lsn" -le "$leader_lsn" ] ||
      fail_round "the follower holds LSN $follower_lsn, past the last LSN $leader_lsn the leader kept"
    answers "$leader" > "$workdir/leader-$r-crash.answers"
    answers "$follower" > "$workdir/follower-$r-crash.answers"
    lost=$(not_in_leader "$workdir/leader-$r-crash.answers" "$workdir/follower-$r-crash.answers")
    if [ "$quiesced" -eq 1 ] && [ "$follower_lsn" -ne "$leader_lsn" ]; then
      fail_round "the follower stopped level at LSN $follower_lsn, but the leader kept $leader_lsn"
    fi
    crash_diverged=0
    check=containment
    if [ "$follower_lsn" -eq "$leader_lsn" ]; then
      check=full
      crash_diverged=$(differing "$workdir/leader-$r-crash.answers" \
        "$workdir/follower-$r-crash.answers")
    fi
    extra=" follower_lsn=$follower_lsn leader_lsn=$leader_lsn not_in_leader=$lost check=$check"
    start_server "$workdir/leader-$r-final" "$leader" --leader --port "$lport"
    lpid=$spid
    start_server "$workdir/follower-$r-final" "$follower" --follow-host 127.0.0.1 \
      --follow-port "$lport"
    fpid=$spid
    fport=$sport
  else
    kill -9 "$fpid"
    wait "$fpid"
    status=$?
    fpid=
    [ "$status" -eq 137 ] || fail_round "killed follower exit status $status, expected 137"
    start_server "$workdir/follower-$r-restart" "$follower" --follow-host 127.0.0.1 \
      --follow-port "$lport"
    fpid=$spid
    fport=$sport
    # The writer runs on while the restarted follower catches up, then stops
    # without the leader going away.
    sleep "$delay"
    kill -9 "$wpid"
    wait_writer
    set -- "$@" "$workdir/acks-$r.txt"
    crash_diverged=0
    lost=0
  fi
  wait_level "$fport" "$lport"
  snapshots=$(field "$(role_line "$fport")" snapshots)
  kill -TERM "$fpid"
  wait "$fpid"
  fpid=
  kill -TERM "$lpid"
  wait "$lpid"
  lpid=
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
  diverged=$((crash_diverged + $(differing "$workdir/leader-$r.answers" "$workdir/follower-$r.answers")))
  echo "round $r/$rounds killed=$target delay=${delay}s acked=${acked:-?} missing=${missing:-?} diverged=$diverged snapshots=${snapshots:-?}$extra"
  [ "$vrc" -eq 0 ] || fail_round "an acknowledged write is missing: $line"
  [ "$diverged" -eq 0 ] || fail_round "the follower differs from the leader on $diverged lines"
  [ "$lost" -eq 0 ] || fail_round "the follower holds $lost answers the leader lacks after its crash"
  total_snapshots=$((total_snapshots + snapshots))
  total_diverged=$((total_diverged + diverged))
  last=$missing
  r=$((r + 1))
done
echo "SUMMARY rounds=$rounds missing=$last diverged=$total_diverged snapshots=$total_snapshots"
