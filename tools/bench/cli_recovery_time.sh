#!/bin/sh
# Measures recovery after a crash on a loaded store: the store is generated
# and loaded with graphstore as cli_load_time.sh does, a graphstore shell
# confirms <ops> changes, the shell is killed with kill -9, and graphstore
# stats reopens the store, which replays the log; its open line holds the
# reopen time and the records replayed. verify then checks the index.
# Ops is at most 4096: a default store checkpoints before the write that
# finds 4096 records in its log, so up to 4096 changes all stay in the log
# and the reopen replays every one of them.
#
# Usage: sh tools/bench/cli_recovery_time.sh <graphstore> <workdir> <users> <friendships> <seed> <ops>
#   <graphstore>  the built graphstore program
#   <workdir>     created when missing; an existing one must be empty
# Prints an args line, the machine, the info lines, the generate and load
# lines, the stats and verify lines after the kill and one recovery line,
# every value raw. Exit 0 when every confirmed change survived, 1 on a FAIL
# line, 2 on a usage error or a non-empty workdir, else the first failing
# command's status.

set -u

me=cli_recovery_time.sh
# A design default: it only bounds a hung shell; the time 4096 synced
# changes take is measured, not assumed.
poll_seconds=600

usage() {
  echo "usage: $me <graphstore> <workdir> <users> <friendships> <seed> <ops>" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
# post: the value of key=value in line $2 for key $1
field() {
  printf '%s\n' "$2" | tr ' ' '\n' | sed -n "s/^$1=//p"
}
if [ "$#" -ne 6 ]; then
  usage
fi
graphstore=$1
workdir=$2
users=$3
friendships=$4
seed=$5
ops=$6
whole "$users" && [ "$users" != 0 ] || usage
# The programs take at most 4294967295 users; the digit count is checked
# first so the comparison never overflows shell arithmetic.
[ "${#users}" -le 10 ] && [ "$users" -le 4294967295 ] || usage
whole "$friendships" || usage
whole "$seed" || usage
whole "$ops" && [ "$ops" != 0 ] && [ "${#ops}" -le 4 ] && [ "$ops" -le 4096 ] || usage
if [ "${#users}" -le 9 ]; then
  if [ "${#friendships}" -gt 18 ] || [ "$friendships" -gt $((users * (users - 1) / 2)) ]; then
    usage
  fi
fi
echo "args $*"

# The script never deletes anything, so a workdir holding files is refused
# rather than cleaned.
if [ -e "$workdir" ]; then
  if [ ! -d "$workdir" ] || [ -n "$(ls -A -- "$workdir")" ]; then
    echo "$me: refusing non-empty workdir $workdir" >&2
    exit 2
  fi
else
  mkdir -p -- "$workdir" || exit 2
fi

uname -srm
if [ "$(uname -s)" = "Darwin" ]; then
  sysctl -n hw.model machdep.cpu.brand_string hw.memsize hw.ncpu \
    hw.perflevel0.physicalcpu hw.perflevel1.physicalcpu
  sw_vers -productVersion
else
  nproc
fi
"$graphstore" info || exit 1

store=$workdir/store.gsdb
gen=$("$graphstore" generate "$workdir/users.txt" --users "$users" --friendships "$friendships" \
  --seed "$seed") || exit $?
echo "$gen"
load=$("$graphstore" load "$store" "$workdir/users.txt") || exit $?
echo "$load"
loaded_users=$(field users "$load")
loaded_records=$(field friend_records "$load")

# Odd changes add a user, even ones befriend the newest added user with the
# one added before it, or with user 0 for the first.
# The commands outgrow a FIFO's buffer, so the writer runs in the background:
# a shell that stops reading blocks only the writer, and the poll loop below
# still times out. This script keeps fd 3 open, so the shell sees no end of
# input until it is killed, and a shell that exits early ends the writer with
# SIGPIPE, not this script.
fifo=$workdir/shell.in
mkfifo "$fifo" || exit 1
"$graphstore" shell "$store" < "$fifo" > "$workdir/shell.out" 2> "$workdir/shell.err" &
pid=$!
exec 3> "$fifo"
(
  i=1
  added=0
  while [ "$i" -le "$ops" ]; do
    if [ $((i % 2)) -eq 1 ]; then
      echo "add-user bench $i 1990 10001"
      added=$((added + 1))
    else
      newest=$((loaded_users + added - 1))
      if [ "$added" -ge 2 ]; then previous=$((newest - 1)); else previous=0; fi
      echo "add-friend $newest $previous"
    fi
    i=$((i + 1))
  done
) >&3 &
writer=$!
# post: the writer is gone and reaped
reap_writer() {
  kill -9 "$writer" 2> /dev/null
  wait "$writer"
}
# post: every shell.err line printed, each after "shell.err: "
shell_errors() {
  sed 's/^/shell.err: /' "$workdir/shell.err" 2> /dev/null
}
waited=0
while :; do
  # Empty until the shell has created shell.out.
  seen=$(grep -c '^added ' "$workdir/shell.out" 2> /dev/null)
  # A failed command leaves the shell running, so its error line is the only
  # sign that the added count will never reach ops.
  if [ -s "$workdir/shell.err" ]; then
    kill -9 "$pid"
    wait "$pid"
    reap_writer
    echo "FAIL shell reported errors after ${seen:-0} of $ops added lines"
    shell_errors
    exit 1
  fi
  [ -n "$seen" ] && [ "$seen" -ge "$ops" ] && break
  if ! kill -0 "$pid" 2> /dev/null; then
    wait "$pid"
    status=$?
    reap_writer
    echo "FAIL shell exited with status $status after ${seen:-0} of $ops added lines"
    shell_errors
    exit 1
  fi
  if [ "$waited" -ge "$poll_seconds" ]; then
    kill -9 "$pid"
    wait "$pid"
    reap_writer
    echo "FAIL saw ${seen:-0} of $ops added lines after $poll_seconds polls of one second"
    shell_errors
    exit 1
  fi
  sleep 1
  waited=$((waited + 1))
done
kill -9 "$pid"
wait "$pid"
status=$?
reap_writer
exec 3>&-
if [ "$status" -ne 137 ]; then
  echo "FAIL shell exit status $status, expected 137 (killed by kill -9)"
  exit 1
fi

# Runs only after the killed shell was reaped, so its lock is released.
stats=$("$graphstore" stats "$store") || exit $?
echo "$stats"
if ! verify=$("$graphstore" verify "$store" 2>&1); then
  echo "FAIL verify: $verify"
  exit 1
fi
echo "$verify"
got_users=$(printf '%s\n' "$stats" | sed -n 1p | tr ' ' '\n' | sed -n 's/^users=//p')
got_records=$(printf '%s\n' "$stats" | sed -n 1p | tr ' ' '\n' | sed -n 's/^friend_records=//p')
want_users=$((loaded_users + (ops + 1) / 2))
want_records=$((loaded_records + 2 * (ops / 2)))
if [ "$got_users" != "$want_users" ]; then
  echo "FAIL users=$got_users after the kill, expected $want_users: $((want_users - got_users)) confirmed users missing"
  exit 1
fi
if [ "$got_records" != "$want_records" ]; then
  echo "FAIL friend_records=$got_records after the kill, expected $want_records: $((want_records - got_records)) confirmed friend records missing"
  exit 1
fi
echo "recovery confirmed=$ops users=$got_users expected_users=$want_users friend_records=$got_records expected_friend_records=$want_records index=ok"
