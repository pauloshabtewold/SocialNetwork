#!/bin/sh
# Runs the milestone 7 benchmark suite on one generated dataset and writes one
# raw output file per measurement. The seven steps of bench_suite.sh run with
# the same scripts and arguments, so each m7 step file compares to its m6
# file, then the warm lookup and open time steps of this directory. A
# required --prefix keeps the before and after runs of one milestone apart in
# one flat directory: the trace check of docs/measurements.md reads only raw
# files directly under docs/measurements/. Every size is a required flag, so
# the command line states every parameter of the run.
#
# Usage: sh tools/bench/m7_suite.sh <build-dir> <workdir> <outdir>
#          --prefix P --users N --friendships M --lookups L --warm-lookups W
#          --thread-lookups T --seed S --recovery-ops R --recovery-repeats Q
#          --open-repeats O --crc-bytes C --small-users U
#          --small-friendships F --queries K --slow-queries J
#   <build-dir>  a build tree holding the bench_suite.sh programs and
#                tools/bench/graphstore_warm_lookup and graphstore_open_time
#   <workdir>    created when missing; an existing one must be empty
#   <outdir>     created when missing; an existing one must be empty
#   P            m7- followed by lower-case letters, such as m7-before
# Writes <outdir>/<P>-suite.txt (the args line and one 'step <name>
# exit=<code>' line per step run) and <outdir>/<P>-<step>.txt holding each
# step's stdout unedited. Paths are printed as given, so relative paths keep
# the output free of local directories. Exit 0 when every step exited 0, 1 at
# the first failed step, 2 on a usage error or a non-empty workdir or outdir.

set -u

me=m7_suite.sh

usage() {
  echo "usage: $me <build-dir> <workdir> <outdir> --prefix P --users N --friendships M" \
    "--lookups L --warm-lookups W --thread-lookups T --seed S --recovery-ops R" \
    "--recovery-repeats Q --open-repeats O --crc-bytes C --small-users U" \
    "--small-friendships F --queries K --slow-queries J" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -ne 33 ]; then
  usage
fi
build=$1
workdir=$2
outdir=$3
args="$*"
shift 3
prefix=; users=; friendships=; lookups=; warm_lookups=; thread_lookups=; seed=
recovery_ops=; recovery_repeats=; open_repeats=; crc_bytes=; small_users=
small_friendships=; queries=; slow_queries=
while [ "$#" -ge 2 ]; do
  if [ "$1" = --prefix ]; then
    [ -z "$prefix" ] || usage
    printf '%s\n' "$2" | grep -qxE 'm7-[a-z]+' || usage
    prefix=$2
    shift 2
    continue
  fi
  whole "$2" || usage
  case $1 in
    --users) [ -z "$users" ] || usage; users=$2 ;;
    --friendships) [ -z "$friendships" ] || usage; friendships=$2 ;;
    --lookups) [ -z "$lookups" ] || usage; lookups=$2 ;;
    --warm-lookups) [ -z "$warm_lookups" ] || usage; warm_lookups=$2 ;;
    --thread-lookups) [ -z "$thread_lookups" ] || usage; thread_lookups=$2 ;;
    --seed) [ -z "$seed" ] || usage; seed=$2 ;;
    --recovery-ops) [ -z "$recovery_ops" ] || usage; recovery_ops=$2 ;;
    --recovery-repeats) [ -z "$recovery_repeats" ] || usage; recovery_repeats=$2 ;;
    --open-repeats) [ -z "$open_repeats" ] || usage; open_repeats=$2 ;;
    --crc-bytes) [ -z "$crc_bytes" ] || usage; crc_bytes=$2 ;;
    --small-users) [ -z "$small_users" ] || usage; small_users=$2 ;;
    --small-friendships) [ -z "$small_friendships" ] || usage; small_friendships=$2 ;;
    --queries) [ -z "$queries" ] || usage; queries=$2 ;;
    --slow-queries) [ -z "$slow_queries" ] || usage; slow_queries=$2 ;;
    *) usage ;;
  esac
  shift 2
done
# The bounds of the step scripts and programs, checked here so a refused run
# creates no directory.
# post: true when $2 friendships fit $1 users, or $1 has more than nine
#       digits and the product would not be safe to compute
pairs_fit() {
  [ "${#1}" -gt 9 ] || { [ "${#2}" -le 18 ] && [ "$2" -le $(($1 * ($1 - 1) / 2)) ]; }
}
for value in "$users" "$lookups" "$warm_lookups" "$thread_lookups" "$recovery_repeats" \
  "$open_repeats" "$crc_bytes" "$small_users" "$queries"; do
  [ "$value" != 0 ] || usage
done
# At most 4294967295 users; the digit count is checked first so the
# comparison never overflows shell arithmetic.
for value in "$users" "$small_users"; do
  [ "${#value}" -le 10 ] && [ "$value" -le 4294967295 ] || usage
done
pairs_fit "$users" "$friendships" || usage
pairs_fit "$small_users" "$small_friendships" || usage
[ "$slow_queries" -le "$queries" ] 2> /dev/null || usage
[ "$recovery_ops" != 0 ] && [ "${#recovery_ops}" -le 4 ] && [ "$recovery_ops" -le 4096 ] || usage
# graphstore_open_time reads at most 1073741824 CRC32 bytes.
[ "${#crc_bytes}" -le 10 ] && [ "$crc_bytes" -le 1073741824 ] || usage

# The script never deletes anything, so a directory holding files is refused
# rather than cleaned.
for pair in "workdir|$workdir" "outdir|$outdir"; do
  label=${pair%%|*}
  dir=${pair#*|}
  if [ -e "$dir" ] && { [ ! -d "$dir" ] || [ -n "$(ls -A -- "$dir")" ]; }; then
    echo "$me: refusing non-empty $label $dir" >&2
    exit 2
  fi
done
mkdir -p -- "$workdir" "$outdir" || exit 2

tools=$(dirname -- "$0")/..
suite=$outdir/$prefix-suite.txt
echo "args $args" > "$suite"

# post: the step's stdout in <outdir>/<prefix>-<name>.txt and its exit code
#       in the suite file; a failed step ends the suite
step() {
  name=$1
  shift
  sh "$@" > "$outdir/$prefix-$name.txt"
  rc=$?
  echo "step $name exit=$rc" >> "$suite"
  if [ "$rc" -ne 0 ]; then
    echo "$me: step $name failed with exit $rc" >&2
    exit 1
  fi
}

step load "$tools/bench/cli_load_time.sh" "$build/tools/cli/graphstore" "$workdir/load" \
  "$users" "$friendships" "$seed"
step lookup-time "$tools/lookup/lookup_time.sh" "$build/tools/lookup/graphstore_lookup" \
  "$workdir/lookup-time" "$users" "$friendships" "$lookups" "$seed"
step read-threads "$tools/lookup/read_threads_time.sh" \
  "$build/tools/lookup/graphstore_read_threads" "$workdir/read-threads" "$users" \
  "$friendships" "$thread_lookups" "$seed"
step recovery-time "$tools/crash/recovery_time.sh" "$build/tools/crash/graphstore_crash" \
  "$workdir/recovery-time" "$recovery_ops" "$recovery_repeats"
step recovery-large "$tools/bench/cli_recovery_time.sh" "$build/tools/cli/graphstore" \
  "$workdir/recovery-large" "$users" "$friendships" "$seed" "$recovery_ops"
step graph-large "$tools/bench/graph_time.sh" "$build/tools/bench/graphstore_graph_bench" \
  "$workdir/graph-large" "$users" "$friendships" "$queries" 0 "$seed"
step graph-small "$tools/bench/graph_time.sh" "$build/tools/bench/graphstore_graph_bench" \
  "$workdir/graph-small" "$small_users" "$small_friendships" "$queries" "$slow_queries" "$seed"
step warm-lookup "$tools/bench/warm_lookup_time.sh" "$build/tools/bench/graphstore_warm_lookup" \
  "$workdir/warm-lookup" "$users" "$friendships" "$warm_lookups" "$seed"
step open-time "$tools/bench/open_time.sh" "$build/tools/bench/graphstore_open_time" \
  "$workdir/open-time" "$users" "$friendships" "$seed" "$recovery_ops" "$open_repeats" \
  "$crc_bytes"
