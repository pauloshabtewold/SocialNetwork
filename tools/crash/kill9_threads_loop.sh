#!/bin/sh
# Kills the crash harness with kill -9 at a seeded random moment in every
# round while several writer threads and reader threads run on one store,
# then verifies that every confirmed change of every writer survived.
#
# Usage: sh tools/crash/kill9_threads_loop.sh <harness> <workdir> <rounds> <seed> <checkpoint-records> <writers> <readers>
#   <harness>  the built graphstore_crash program
#   <workdir>  created when missing; an existing one must be empty
# Prints an args line, the harness info lines, one line per round and a
# SUMMARY line. Exit 0 when every round verified, 1 on the first failed round,
# 2 on a usage error or a non-empty workdir.

set -u

me=kill9_threads_loop.sh
usage() {
  echo "usage: $me <harness> <workdir> <rounds> <seed> <checkpoint-records> <writers> <readers>" >&2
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
harness=$1
workdir=$2
rounds=$3
seed=$4
checkpoint=$5
writers=$6
readers=$7
whole "$rounds" && [ "$rounds" != 0 ] || usage
whole "$seed" || usage
whole "$checkpoint" && [ "$checkpoint" != 0 ] || usage
whole "$writers" || usage
whole "$readers" || usage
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

"$harness" info || exit 1

lines=""
r=1
while [ "$r" -le "$rounds" ]; do
  # The same awk-seeded delays as kill9_loop.sh: awk srand gives the same
  # values under dash and macOS sh, which have no common $RANDOM.
  delay=$(awk -v s="$seed" -v r="$r" 'BEGIN { srand(s * 1000 + r); printf "%.3f", 0.05 + rand() * 0.45 }')
  "$harness" write-threads "$workdir" --seed $((seed * 1000 + r)) --writers "$writers" \
    --readers "$readers" --checkpoint-records "$checkpoint" &
  pid=$!
  sleep "$delay"
  kill -9 "$pid"
  wait "$pid"
  status=$?
  if [ "$status" -ne 137 ]; then
    echo "FAIL round $r/$rounds: write-threads exit status $status, expected 137 (killed by kill -9)"
    exit 1
  fi
  if ! line=$("$harness" verify-threads "$workdir" --writers "$writers"); then
    echo "FAIL round $r/$rounds: $line"
    exit 1
  fi
  echo "round $r/$rounds delay=${delay}s $line"
  lines="$lines$line
"
  r=$((r + 1))
done

# confirmed is cumulative over the rounds, so the last round holds the total;
# inflight, applied and absent count each round's attempts, so they are
# summed. The median is the lower middle value, so it is always one of the
# raw values.
printf '%s' "$lines" | awk -v writers="$writers" -v readers="$readers" '
  {
    for (i = 1; i <= NF; i++) {
      split($i, kv, "=")
      v[kv[1]] = kv[2]
    }
    n++
    confirmed = v["confirmed"]
    inflight += v["inflight"]
    applied += v["applied"]
    absent += v["absent"]
    us[n] = v["recovery_us"] + 0
  }
  END {
    for (i = 2; i <= n; i++) {
      x = us[i]
      for (j = i - 1; j >= 1 && us[j] > x; j--) us[j + 1] = us[j]
      us[j + 1] = x
    }
    printf "SUMMARY rounds=%d writers=%d readers=%d confirmed=%d inflight_attempts=%d applied=%d absent=%d", n, writers, readers, confirmed, inflight, applied, absent
    printf " recovery_us_min=%d recovery_us_median=%d recovery_us_max=%d\n", us[1], us[int((n + 1) / 2)], us[n]
  }'
