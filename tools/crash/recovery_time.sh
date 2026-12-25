#!/bin/sh
# Measures recovery time after a crash: per repeat the crash harness writer
# makes <ops> confirmed changes with no checkpoint, holds, is killed with
# kill -9, and verify times the whole DurableNetwork::open (file opens, log
# replay, log reset, index build and Network load) in microseconds.
# With ops 4096 and --checkpoint-records 4097 no checkpoint runs, so the log
# reaches 4096 records, the longest log a default store (checkpointRecords
# 4096) replays. The time holds for this harness's op mix: replay cost also
# grows with the page images per record and with the store size.
#
# Usage: sh tools/crash/recovery_time.sh <harness> <workdir> <ops> <repeats>
#   <harness>  the built graphstore_crash program
#   <workdir>  created when missing; an existing one must be empty
# Prints an args line, the machine, the harness info lines and one line per
# repeat, every value raw. Exit 0 when every repeat verified, 1 on a failed
# repeat, 2 on a usage error or a non-empty workdir.

set -u

me=recovery_time.sh
# A design default: it only bounds a hung writer; a run of 4096 synced
# changes takes a number of seconds that is measured, not assumed.
poll_seconds=600

usage() {
  echo "usage: $me <harness> <workdir> <ops> <repeats>" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -ne 4 ]; then
  usage
fi
harness=$1
workdir=$2
ops=$3
repeats=$4
whole "$ops" || usage
whole "$repeats" && [ "$repeats" != 0 ] || usage
echo "args $*"

# The script never deletes anything, so a workdir holding files is refused
# rather than cleaned.
if [ -e "$workdir" ]; then
  if [ ! -d "$workdir" ] || [ -n "$(ls -A "$workdir")" ]; then
    echo "$me: refusing non-empty workdir $workdir" >&2
    exit 2
  fi
else
  mkdir -p "$workdir" || exit 2
fi

# Raw command output, one value per line, so each line can be matched
# against the command that produced it.
uname -srm
if [ "$(uname -s)" = "Darwin" ]; then
  sysctl -n hw.model machdep.cpu.brand_string hw.memsize
  sw_vers -productVersion
fi
"$harness" info || exit 1

i=1
while [ "$i" -le "$repeats" ]; do
  dir="$workdir/rep$i"
  mkdir "$dir" || exit 1
  # checkpoint-records ops + 1 keeps every change in the log, so verify
  # replays exactly <ops> records.
  "$harness" write "$dir" --seed "$i" --checkpoint-records $((ops + 1)) --hold-after "$ops" &
  pid=$!
  waited=0
  while [ ! -e "$dir/held" ]; do
    if ! kill -0 "$pid" 2>/dev/null; then
      echo "FAIL repeat $i: the writer exited before holding"
      exit 1
    fi
    if [ "$waited" -ge "$poll_seconds" ]; then
      kill -9 "$pid"
      echo "FAIL repeat $i: no held file after $poll_seconds polls of one second"
      exit 1
    fi
    sleep 1
    waited=$((waited + 1))
  done
  kill -9 "$pid"
  wait "$pid"
  status=$?
  if [ "$status" -ne 137 ]; then
    echo "FAIL repeat $i: writer exit status $status, expected 137 (killed by kill -9)"
    exit 1
  fi
  if ! line=$("$harness" verify "$dir"); then
    echo "FAIL repeat $i: $line"
    exit 1
  fi
  echo "repeat $i $line"
  i=$((i + 1))
done
