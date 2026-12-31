#!/bin/sh
# Kills graphstore_txn_crash run with kill -9 at a seeded moment in every
# round while it commits multi-record transactions, then checks with
# graphstore_txn_crash verify that every acknowledged transaction is wholly in
# the store and the one in flight is wholly there or wholly absent. A
# transaction is acknowledged by its 'committed txn=' line, which the program
# prints only after the transaction's closing log record is synced. A round
# that prints no such line acknowledges every transaction before the number on
# its 'start txn=' line, which the program prints once the store is open.
#
# Usage: sh tools/txn_crash/txn_kill9_loop.sh <build-dir> <workdir>
#          --rounds R --seed S --users U0 --friendships F0
#          --txn-users U --txn-friendships F
#   <build-dir>  a build tree holding tools/cli/graphstore and
#                tools/txn_crash/graphstore_txn_crash
#   <workdir>    created when missing; an existing one must be empty
#   U0, F0       the seeded store loaded before the first round
#   U, F         the new users and friendships of each transaction
# Prints an args line, the program info lines, the graphstore load line, one
# 'round <r>/<R> delay=<d>s acked=<a> partial=<p> lost=<l>
# max_group_records=<k>' line per round, with k the most log records one
# acknowledged commit wrote so far, and a 'SUMMARY rounds=<R> partial=<sum>
# lost=<sum> max_group_records=<max>' line. Paths are printed as given. Exit 0
# when every round had partial=0 and lost=0, 1 at the first failed round, 2 on
# a usage error or a non-empty workdir.

set -u

me=txn_kill9_loop.sh
usage() {
  echo "usage: $me <build-dir> <workdir> --rounds R --seed S --users U0 --friendships F0" \
    "--txn-users U --txn-friendships F" >&2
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
rounds=; seed=; users=; friendships=; txn_users=; txn_friendships=
while [ "$#" -ge 2 ]; do
  whole "$2" || usage
  case $1 in
    --rounds) [ -z "$rounds" ] || usage; rounds=$2 ;;
    --seed) [ -z "$seed" ] || usage; seed=$2 ;;
    --users) [ -z "$users" ] || usage; users=$2 ;;
    --friendships) [ -z "$friendships" ] || usage; friendships=$2 ;;
    --txn-users) [ -z "$txn_users" ] || usage; txn_users=$2 ;;
    --txn-friendships) [ -z "$txn_friendships" ] || usage; txn_friendships=$2 ;;
    *) usage ;;
  esac
  shift 2
done
[ "$rounds" != 0 ] && [ "${#rounds}" -le 9 ] || usage
[ "${#seed}" -le 9 ] || usage
[ "$users" != 0 ] && [ "${#users}" -le 9 ] || usage
[ "${#friendships}" -le 18 ] && [ "$friendships" -le $((users * (users - 1) / 2)) ] || usage
[ "$txn_users" != 0 ] && [ "${#txn_users}" -le 6 ] || usage
[ "${#txn_friendships}" -le 6 ] || usage

# The script never deletes anything, so a workdir holding files is refused
# rather than cleaned.
if [ -e "$workdir" ] && { [ ! -d "$workdir" ] || [ -n "$(ls -A -- "$workdir")" ]; }; then
  echo "$me: refusing non-empty workdir $workdir" >&2
  exit 2
fi
mkdir -p -- "$workdir" || exit 2

gs=$build/tools/cli/graphstore
crash=$build/tools/txn_crash/graphstore_txn_crash
store=$workdir/store.gsdb
shape="--seed $seed --txn-users $txn_users --txn-friendships $txn_friendships"

echo "$echo_args"
"$crash" info || exit 1
"$gs" generate "$workdir/users.txt" --users "$users" --friendships "$friendships" \
  --seed "$seed" > "$workdir/generate.out" || exit 1
"$gs" load "$store" "$workdir/users.txt" || exit 1

# post: a FAIL line for round $r with the reason, then exit 1
fail_round() {
  echo "FAIL round $r/$rounds: $1"
  exit 1
}

acked=0
max_records=0
sum_partial=0
sum_lost=0
r=1
while [ "$r" -le "$rounds" ]; do
  # awk srand gives the same seeded delays under dash and macOS sh, which
  # have no common $RANDOM.
  delay=$(awk -v s="$seed" -v r="$r" 'BEGIN { srand(s + r); printf "%.3f", 0.2 + rand() * 0.8 }')
  # shape is left unquoted to split into words: it holds flags and whole numbers only.
  # shellcheck disable=SC2086
  "$crash" run "$store" $shape > "$workdir/run-$r.out" 2> "$workdir/run-$r.err" &
  pid=$!
  sleep "$delay"
  kill -9 "$pid" 2> /dev/null
  wait "$pid"
  status=$?
  if [ "$status" -ne 137 ]; then
    cat "$workdir/run-$r.err"
    fail_round "run exit status $status, expected 137 (killed by kill -9)"
  fi
  # A line cut by the kill has no line end and is not counted.
  last=$(sed -n 's/^committed txn=\([0-9][0-9]*\) records=\([0-9][0-9]*\)$/\1 \2/p' \
    "$workdir/run-$r.out" | tail -n 1)
  start=$(sed -n 's/^start txn=\([0-9][0-9]*\)$/\1/p' "$workdir/run-$r.out")
  if [ -n "$last" ]; then
    acked=${last% *}
  elif [ -n "$start" ]; then
    acked=$((start - 1))
  fi
  most=$(sed -n 's/^committed txn=[0-9][0-9]* records=\([0-9][0-9]*\)$/\1/p' \
    "$workdir/run-$r.out" | sort -n | tail -n 1)
  if [ -n "$most" ] && [ "$most" -gt "$max_records" ]; then
    max_records=$most
  fi
  # shellcheck disable=SC2086
  line=$("$crash" verify "$store" $shape --acked "$acked" 2> "$workdir/verify-$r.err")
  vrc=$?
  partial=$(printf '%s\n' "$line" | sed -n 's/.* partial=\([0-9]*\) .*/\1/p')
  lost=$(printf '%s\n' "$line" | sed -n 's/.* lost=\([0-9]*\) .*/\1/p')
  echo "round $r/$rounds delay=${delay}s acked=$acked partial=${partial:-?} lost=${lost:-?} max_group_records=$max_records"
  if [ "$vrc" -ne 0 ]; then
    cat "$workdir/verify-$r.err"
    fail_round "verify exit status $vrc: $line"
  fi
  sum_partial=$((sum_partial + partial))
  sum_lost=$((sum_lost + lost))
  r=$((r + 1))
done
echo "SUMMARY rounds=$rounds partial=$sum_partial lost=$sum_lost max_group_records=$max_records"
