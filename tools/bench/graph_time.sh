#!/bin/sh
# Measures graph query time: graphstore_graph_bench loads <users> users and
# <friendships> friendships into a fresh store in <workdir> and times
# <queries> shortest path and groups calls and <slow-queries> friend
# suggestion and distance calls. Suggestions and distance run one search per
# user, so on a large store <slow-queries> 0 times only the other two.
#
# Usage: sh tools/bench/graph_time.sh <program> <workdir> <users> <friendships> <queries> <slow-queries> <seed>
#   <program>  the built graphstore_graph_bench program
#   <workdir>  created when missing; an existing one must be empty
# Prints an args line, the machine, the program's info lines and its output,
# every value raw. Exits with the program's status, or 2 on a usage error or
# a non-empty workdir.

set -u

me=graph_time.sh

usage() {
  echo "usage: $me <program> <workdir> <users> <friendships> <queries> <slow-queries> <seed>" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -ne 7 ]; then
  usage
fi
program=$1
workdir=$2
users=$3
friendships=$4
queries=$5
slow=$6
seed=$7
whole "$users" && [ "$users" != 0 ] || usage
# The programs take at most 4294967295 users; the digit count is checked
# first so the comparison never overflows shell arithmetic.
[ "${#users}" -le 10 ] && [ "$users" -le 4294967295 ] || usage
whole "$friendships" || usage
whole "$queries" && [ "$queries" != 0 ] || usage
whole "$slow" || usage
whole "$seed" || usage
# Checked here as well as in the program so a refused run creates no
# workdir. The pair count is computed only where it fits shell arithmetic.
[ "$slow" -le "$queries" ] 2> /dev/null || usage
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

# Raw command output, one value per line, so each line can be matched
# against the command that produced it.
uname -srm
if [ "$(uname -s)" = "Darwin" ]; then
  sysctl -n hw.model machdep.cpu.brand_string hw.memsize hw.ncpu \
    hw.perflevel0.physicalcpu hw.perflevel1.physicalcpu
  sw_vers -productVersion
else
  nproc
fi
"$program" info || exit 1
"$program" "$workdir" --users "$users" --friendships "$friendships" --queries "$queries" \
  --slow-queries "$slow" --seed "$seed"
