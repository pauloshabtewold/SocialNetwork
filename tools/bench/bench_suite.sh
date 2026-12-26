#!/bin/sh
# Runs the milestone 6 benchmark suite on one generated dataset and writes one
# raw output file per measurement. It drives the real programs through their
# own scripts: the milestone 4 and 5 lookup, read-thread and harness recovery
# scripts unchanged, and the load, loaded-store recovery and graph query
# scripts in this directory. Every size is a required flag, so the command
# line states every parameter of the run.
#
# Usage: sh tools/bench/bench_suite.sh <build-dir> <workdir> <outdir>
#          --users N --friendships M --lookups L --thread-lookups T --seed S
#          --recovery-ops R --recovery-repeats P --small-users U
#          --small-friendships F --queries Q --slow-queries K
#   <build-dir>  a build tree holding tools/cli/graphstore, tools/lookup/
#                graphstore_lookup and graphstore_read_threads,
#                tools/crash/graphstore_crash and tools/bench/graphstore_graph_bench
#   <workdir>    created when missing; an existing one must be empty
#   <outdir>     created when missing; an existing one must be empty
# Writes <outdir>/m6-suite.txt (the args line and one 'step <name> exit=<code>'
# line per step run) and <outdir>/m6-<step>.txt holding each step's stdout
# unedited. Paths are printed as given, so relative paths keep the output
# free of local directories. Exit 0 when every step exited 0, 1 at the first
# failed step, 2 on a usage error or a non-empty workdir or outdir.

set -u

me=bench_suite.sh

usage() {
  echo "usage: $me <build-dir> <workdir> <outdir> --users N --friendships M --lookups L" \
    "--thread-lookups T --seed S --recovery-ops R --recovery-repeats P --small-users U" \
    "--small-friendships F --queries Q --slow-queries K" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -ne 25 ]; then
  usage
fi
build=$1
workdir=$2
outdir=$3
args="$*"
shift 3
users=; friendships=; lookups=; thread_lookups=; seed=; recovery_ops=; recovery_repeats=
small_users=; small_friendships=; queries=; slow_queries=
while [ "$#" -ge 2 ]; do
  whole "$2" || usage
  case $1 in
    --users) [ -z "$users" ] || usage; users=$2 ;;
    --friendships) [ -z "$friendships" ] || usage; friendships=$2 ;;
    --lookups) [ -z "$lookups" ] || usage; lookups=$2 ;;
    --thread-lookups) [ -z "$thread_lookups" ] || usage; thread_lookups=$2 ;;
    --seed) [ -z "$seed" ] || usage; seed=$2 ;;
    --recovery-ops) [ -z "$recovery_ops" ] || usage; recovery_ops=$2 ;;
    --recovery-repeats) [ -z "$recovery_repeats" ] || usage; recovery_repeats=$2 ;;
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
pairs_fit() {
  [ "${#1}" -gt 9 ] || { [ "${#2}" -le 18 ] && [ "$2" -le $(($1 * ($1 - 1) / 2)) ]; }
}
for value in "$users" "$lookups" "$thread_lookups" "$recovery_repeats" "$small_users" "$queries"; do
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
suite=$outdir/m6-suite.txt
echo "args $args" > "$suite"

# post: the step's stdout in <outdir>/m6-<name>.txt and its exit code in
#       m6-suite.txt; a failed step ends the suite
step() {
  name=$1
  shift
  sh "$@" > "$outdir/m6-$name.txt"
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
