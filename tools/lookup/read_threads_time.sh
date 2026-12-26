#!/bin/sh
# Measures read speed with 1, 2, 4 and 8 threads: graphstore_read_threads
# loads <users> users and <friendships> friendships into a fresh store in
# <workdir> and answers <lookups> index lookups split over each thread count
# on one shared store.
#
# Usage: sh tools/lookup/read_threads_time.sh <program> <workdir> <users> <friendships> <lookups> <seed>
#   <program>  the built graphstore_read_threads program
#   <workdir>  created when missing; an existing one must be empty
# Prints an args line, the machine with its core counts, the program's info
# lines and its output, every value raw. Exits with the program's status, or
# 2 on a usage error or a non-empty workdir.

set -u

me=read_threads_time.sh

usage() {
  echo "usage: $me <program> <workdir> <users> <friendships> <lookups> <seed>" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -ne 6 ]; then
  usage
fi
program=$1
workdir=$2
users=$3
friendships=$4
lookups=$5
seed=$6
whole "$users" && [ "$users" != 0 ] || usage
whole "$friendships" || usage
whole "$lookups" && [ "$lookups" != 0 ] || usage
whole "$seed" || usage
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
# against the command that produced it. The core counts say how many of the
# 8 threads can run at once and on which kind of core.
uname -srm
if [ "$(uname -s)" = "Darwin" ]; then
  sysctl -n hw.model machdep.cpu.brand_string hw.memsize hw.ncpu \
    hw.perflevel0.physicalcpu hw.perflevel1.physicalcpu
  sw_vers -productVersion
else
  nproc
fi
"$program" info || exit 1
"$program" "$workdir" --users "$users" --friendships "$friendships" --lookups "$lookups" \
  --seed "$seed"
