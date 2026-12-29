#!/bin/sh
# Runs the milestone 8 server load test: one store generated and loaded with
# the graphstore CLI, one graphstore_server on it, a graphstore_loadgen read
# run for each client count and then a mixed run for each, then the server
# stopped and the store verified. Read runs go first so they run on the store
# as generated; mixed runs then grow it by known amounts. Every size is a
# required flag, so the args line states every parameter of the run.
#
# Usage: sh tools/server/m8_suite.sh <build-dir> <workdir> <outdir>
#          --users N --friendships M --seed S --requests R --clients C1,C2,...
#   <build-dir>  a build tree holding tools/cli/graphstore and
#                tools/server/graphstore_server and graphstore_loadgen
#   <workdir>    created when missing; an existing one must be empty
#   <outdir>     created when missing; an existing one must be empty
#   C1,C2,...    client counts, each 1 to 63 and a divisor of R
# Writes <outdir>/m8-suite.txt (the args line and one 'step <name>
# exit=<code>' line per step run) and <outdir>/m8-server-load.txt: the args
# line, uname -srm, on Darwin the sysctl and sw_vers machine lines, the four
# server info lines, the graphstore load line, the server's listening line,
# one run line per mode and client count, the server's stopped line, the
# verify line and the stats and open lines of graphstore stats. Paths are
# printed as given, so relative paths keep the output free of local
# directories. Exit 0 when every step exited 0, 1 at the first failed step
# (with the server stopped), 2 on a usage error or a non-empty workdir or
# outdir.

set -u

me=m8_suite.sh

usage() {
  echo "usage: $me <build-dir> <workdir> <outdir> --users N --friendships M --seed S" \
    "--requests R --clients C1,C2,..." >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -ne 13 ]; then
  usage
fi
build=$1
workdir=$2
outdir=$3
args="$*"
shift 3
users=; friendships=; seed=; requests=; clients=
while [ "$#" -ge 2 ]; do
  if [ "$1" = --clients ]; then
    [ -z "$clients" ] || usage
    printf '%s\n' "$2" | grep -qxE '[1-9][0-9]?(,[1-9][0-9]?)*' || usage
    clients=$2
    shift 2
    continue
  fi
  whole "$2" || usage
  case $1 in
    --users) [ -z "$users" ] || usage; users=$2 ;;
    --friendships) [ -z "$friendships" ] || usage; friendships=$2 ;;
    --seed) [ -z "$seed" ] || usage; seed=$2 ;;
    --requests) [ -z "$requests" ] || usage; requests=$2 ;;
    *) usage ;;
  esac
  shift 2
done
# The bounds of graphstore generate and graphstore_loadgen, checked here so
# a refused run creates no directory. Digit counts come first so the
# comparisons never overflow shell arithmetic.
[ "$users" != 0 ] && [ "${#users}" -le 10 ] && [ "$users" -le 4294967295 ] || usage
[ "${#users}" -gt 9 ] || { [ "${#friendships}" -le 18 ] &&
  [ "$friendships" -le $((users * (users - 1) / 2)) ]; } || usage
[ "$requests" != 0 ] && [ "${#requests}" -le 18 ] || usage
# The client counts split at the commas, as one space-separated list.
client_list=$(IFS=,; printf '%s ' $clients)
for c in $client_list; do
  [ "$c" -le 63 ] && [ $((requests % c)) -eq 0 ] || usage
done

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

gs=$build/tools/cli/graphstore
server=$build/tools/server/graphstore_server
loadgen=$build/tools/server/graphstore_loadgen
store=$workdir/store.gsdb
suite=$outdir/m8-suite.txt
raw=$outdir/m8-server-load.txt
server_pid=

# post: a running server sent SIGTERM and reaped
stop_server() {
  if [ -n "$server_pid" ]; then
    kill -TERM "$server_pid" 2> /dev/null
    wait "$server_pid"
    server_pid=
  fi
}
trap stop_server EXIT

# post: 'step <name> exit=<code>' in the suite file; a failed step stops the
# server and ends the suite
record() {
  echo "step $1 exit=$2" >> "$suite"
  if [ "$2" -ne 0 ]; then
    echo "$me: step $1 failed with exit $2" >&2
    stop_server
    exit 1
  fi
}

echo "args $args" > "$suite"
echo "args $args" > "$raw"
# Raw command output, one value per line, so each line can be matched
# against the command that produced it.
uname -srm >> "$raw"
if [ "$(uname -s)" = "Darwin" ]; then
  sysctl -n hw.model machdep.cpu.brand_string hw.memsize hw.ncpu \
    hw.perflevel0.physicalcpu hw.perflevel1.physicalcpu >> "$raw"
  sw_vers -productVersion >> "$raw"
fi
"$server" info >> "$raw" || { echo "$me: graphstore_server info failed" >&2; exit 1; }

"$gs" generate "$workdir/users.txt" --users "$users" --friendships "$friendships" \
  --seed "$seed" > "$workdir/generate.out"
record generate $?
"$gs" load "$store" "$workdir/users.txt" > "$workdir/load.out"
rc=$?
cat "$workdir/load.out" >> "$raw"
record load "$rc"

"$server" "$store" --port 0 > "$workdir/server.out" 2> "$workdir/server.err" &
server_pid=$!
port=
# Up to 60 seconds for the listening line: a sanitizer build starts slowly.
i=0
while [ "$i" -lt 600 ]; do
  port=$(sed -n 's/^listening host=[0-9.]* port=\([0-9][0-9]*\) .*/\1/p' "$workdir/server.out")
  [ -n "$port" ] && break
  kill -0 "$server_pid" 2> /dev/null || break
  sleep 0.1
  i=$((i + 1))
done
grep '^listening ' "$workdir/server.out" >> "$raw"
if [ -n "$port" ]; then
  record server-start 0
else
  cat "$workdir/server.err" >&2
  record server-start 1
fi

for mode in read mixed; do
  for c in $client_list; do
    "$loadgen" run --port "$port" --mode "$mode" --clients "$c" --requests "$requests" \
      --seed "$seed" > "$workdir/run.out" 2> "$workdir/run.err"
    rc=$?
    cat "$workdir/run.out" >> "$raw"
    [ "$rc" -eq 0 ] || cat "$workdir/run.err" >&2
    record "run-$mode-$c" "$rc"
  done
done

kill -TERM "$server_pid"
wait "$server_pid"
rc=$?
server_pid=
grep '^stopped ' "$workdir/server.out" >> "$raw"
# A ThreadSanitizer report fails the step even when the server exited 0.
if grep -q ThreadSanitizer "$workdir/server.err"; then
  cat "$workdir/server.err" >&2
  [ "$rc" -ne 0 ] || rc=1
fi
record server-stop "$rc"

"$gs" verify "$store" > "$workdir/verify.out"
rc=$?
cat "$workdir/verify.out" >> "$raw"
record verify "$rc"
"$gs" stats "$store" > "$workdir/stats.out"
rc=$?
cat "$workdir/stats.out" >> "$raw"
record stats "$rc"
exit 0
