#!/bin/sh
# Measures the warm lookups of graphstore_warm_lookup on another engine:
# graphstore_baseline loads <users> users and <friendships> friendships into
# <engine> (map: std::unordered_map in memory; sqlite: a database file in
# <workdir>) and times <lookups> lookups of each kind per call and as one
# batch.
#
# Usage: sh tools/baseline/baseline_time.sh <program> <workdir> <engine> <users> <friendships> <lookups> <seed>
#   <program>  the built graphstore_baseline program
#   <workdir>  created when missing; an existing one must be empty
#   <engine>   map or sqlite
# Prints an args line, the machine with its core counts, the program's info
# lines and its output, every value raw. Exits with the program's status, or
# 2 on a usage error or a non-empty workdir.

set -u

me=baseline_time.sh

usage() {
  echo "usage: $me <program> <workdir> <engine> <users> <friendships> <lookups> <seed>" >&2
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
engine=$3
users=$4
friendships=$5
lookups=$6
seed=$7
case $engine in
  map | sqlite) ;;
  *) usage ;;
esac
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
"$program" "$workdir" --engine "$engine" --users "$users" --friendships "$friendships" \
  --lookups "$lookups" --seed "$seed"
