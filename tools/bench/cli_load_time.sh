#!/bin/sh
# Measures loading a users file with the graphstore command-line tool:
# graphstore generate writes <users> users and <friendships> friendships drawn
# from <seed>, graphstore load reads the file and stores it in a fresh store,
# and a fresh graphstore stats and verify reopen and check the store.
#
# Usage: sh tools/bench/cli_load_time.sh <graphstore> <workdir> <users> <friendships> <seed>
#   <graphstore>  the built graphstore program
#   <workdir>     created when missing; an existing one must be empty
# Prints an args line, the machine, the info lines and each command's output,
# every value raw. Exit 0 when every command succeeded and the load counts
# equal the generated ones, 1 on a FAIL line, 2 on a usage error or a
# non-empty workdir, else the first failing command's status.

set -u

me=cli_load_time.sh

usage() {
  echo "usage: $me <graphstore> <workdir> <users> <friendships> <seed>" >&2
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
if [ "$#" -ne 5 ]; then
  usage
fi
graphstore=$1
workdir=$2
users=$3
friendships=$4
seed=$5
whole "$users" && [ "$users" != 0 ] || usage
# The programs take at most 4294967295 users; the digit count is checked
# first so the comparison never overflows shell arithmetic.
[ "${#users}" -le 10 ] && [ "$users" -le 4294967295 ] || usage
whole "$friendships" || usage
whole "$seed" || usage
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

# Each command runs after the previous one exited: one process per store.
gen=$("$graphstore" generate "$workdir/users.txt" --users "$users" --friendships "$friendships" \
  --seed "$seed") || exit $?
echo "$gen"
load=$("$graphstore" load "$workdir/store.gsdb" "$workdir/users.txt") || exit $?
echo "$load"
"$graphstore" stats "$workdir/store.gsdb" || exit $?
"$graphstore" verify "$workdir/store.gsdb" || exit $?
for key in users friendships; do
  got=$(field "$key" "$load")
  want=$(field "$key" "$gen")
  if [ -z "$got" ] || [ -z "$want" ]; then
    echo "FAIL no $key= value in the load line '$load' or the generate line '$gen'"
    exit 1
  fi
  if [ "$got" != "$want" ]; then
    echo "FAIL load $key=$got differs from generated $key=$want"
    exit 1
  fi
done
