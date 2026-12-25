#!/bin/sh
# Kills the crash harness writer with kill -9 at a seeded random moment in
# every round, then verifies that every confirmed change survived.
#
# Usage: sh tools/crash/kill9_loop.sh <harness> <workdir> <rounds> [seed] [checkpoint-records]
#   <harness>  the built graphstore_crash program
#   <workdir>  created when missing; an existing one must be empty
# Prints an args line, the harness info lines, one line per round and a
# SUMMARY line. Exit 0 when every round verified, 1 on the first failed round,
# 2 on a usage error or a non-empty workdir.

set -u

me=kill9_loop.sh
usage() {
  echo "usage: $me <harness> <workdir> <rounds> [seed] [checkpoint-records]" >&2
  exit 2
}
# Decimal digits with no leading zero, so shell arithmetic never reads octal.
whole() {
  case $1 in
    '' | *[!0-9]* | 0?*) return 1 ;;
  esac
}
if [ "$#" -lt 3 ] || [ "$#" -gt 5 ]; then
  usage
fi
harness=$1
workdir=$2
rounds=$3
seed=${4:-1}
checkpoint=${5:-4096}
whole "$rounds" && [ "$rounds" != 0 ] || usage
whole "$seed" || usage
whole "$checkpoint" && [ "$checkpoint" != 0 ] || usage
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
  # awk srand gives the same seeded delays under dash and macOS sh, which
  # have no common $RANDOM.
  delay=$(awk -v s="$seed" -v r="$r" 'BEGIN { srand(s * 1000 + r); printf "%.3f", 0.05 + rand() * 0.45 }')
  "$harness" write "$workdir" --seed $((seed * 1000 + r)) --checkpoint-records "$checkpoint" &
  pid=$!
  sleep "$delay"
  kill -9 "$pid"
  wait "$pid"
  status=$?
  if [ "$status" -ne 137 ]; then
    echo "FAIL round $r/$rounds: writer exit status $status, expected 137 (killed by kill -9)"
    exit 1
  fi
  if ! line=$("$harness" verify "$workdir"); then
    echo "FAIL round $r/$rounds: $line"
    exit 1
  fi
  echo "round $r/$rounds delay=${delay}s $line"
  lines="$lines$line
"
  r=$((r + 1))
done

# confirmed is cumulative over the rounds, so the last round holds the total.
# The median is the lower middle value, so it is always one of the raw values.
printf '%s' "$lines" | awk '
  {
    for (i = 1; i <= NF; i++) {
      split($i, kv, "=")
      v[kv[1]] = kv[2]
    }
    n++
    confirmed = v["confirmed"]
    if (v["inflight"] != "none") inflight++
    if (v["resolved"] == "applied") applied++
    if (v["resolved"] == "absent") absent++
    us[n] = v["recovery_us"] + 0
  }
  END {
    for (i = 2; i <= n; i++) {
      x = us[i]
      for (j = i - 1; j >= 1 && us[j] > x; j--) us[j + 1] = us[j]
      us[j + 1] = x
    }
    printf "SUMMARY rounds=%d confirmed=%d inflight_rounds=%d applied=%d absent=%d", n, confirmed, inflight, applied, absent
    printf " recovery_us_min=%d recovery_us_median=%d recovery_us_max=%d\n", us[1], us[int((n + 1) / 2)], us[n]
  }'
