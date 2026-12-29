#!/bin/sh
# Measures store open time and CRC32 throughput: graphstore_open_time loads
# <users> users and <friendships> friendships into a fresh store in
# <workdir>, times <repeats> clean opens of the store and of the network, the
# same opens of copies left with <ops> logged operations to replay, and
# <repeats> CRC32 passes over <crc-bytes> seeded bytes.
#
# Usage: sh tools/bench/open_time.sh <program> <workdir> <users> <friendships> <seed> <ops> <repeats> <crc-bytes>
#   <program>  the built graphstore_open_time program
#   <workdir>  created when missing; an existing one must be empty
# Prints an args line, the machine with its core counts, the program's info
# lines and its output, every value raw. Exits with the program's status, or
# 2 on a usage error or a non-empty workdir.

set -u

me=open_time.sh

usage() {
  echo "usage: $me <program> <workdir> <users> <friendships> <seed> <ops> <repeats> <crc-bytes>" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -ne 8 ]; then
  usage
fi
program=$1
workdir=$2
users=$3
friendships=$4
seed=$5
ops=$6
repeats=$7
crc_bytes=$8
whole "$users" && [ "$users" != 0 ] || usage
whole "$friendships" || usage
whole "$seed" || usage
whole "$ops" && [ "$ops" != 0 ] || usage
whole "$repeats" && [ "$repeats" != 0 ] || usage
whole "$crc_bytes" && [ "$crc_bytes" != 0 ] || usage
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
"$program" "$workdir" --users "$users" --friendships "$friendships" --seed "$seed" \
  --ops "$ops" --repeats "$repeats" --crc-bytes "$crc_bytes"
