#!/bin/sh
# Runs the full test suite under ThreadSanitizer in its own build directory:
# clang rejects thread together with address, so the TSan build can never
# share the ASan one.
#
# Usage: sh tools/ci/tsan_suite.sh <build-dir>
#   <build-dir>  configured as Debug with GRAPHSTORE_SANITIZE=thread; a dir
#                whose CMakeCache.txt holds another GRAPHSTORE_SANITIZE value
#                is refused untouched, because reconfiguring it would drop
#                that build
# Prints an args line, uname -srm, the graphstore_crash info lines, the ctest
# summary lines and tsan_warnings=<count of ThreadSanitizer warnings in the
# output of every test except the TSan canary>.
# Each test is bounded by ctest --timeout 1800 (seconds), so a hung test, such
# as one stuck in TSan report symbolization, fails instead of stalling the
# suite; the slowest TSan test measured so far took 1171.84 s.
# Exits:
#   0  every test passed and the warning count is 0
#   1  a test failed or timed out (any non-zero ctest status, such as its 8,
#      maps to 1), the warning count is not 0, or the
#      configure, build or graphstore_crash info step failed; a failed
#      configure or build prints the last 30 lines of its log and then a
#      "FAIL configure <dir>" or "FAIL build <dir>" line, which tells them apart
#   2  a usage error, a refused build dir, or a failed setup step (finding the
#      repo root or creating the build dir)

set -u

me=tsan_suite.sh
if [ "$#" -ne 1 ]; then
  echo "usage: $me <build-dir>" >&2
  exit 2
fi
dir=$1
root=$(cd "$(dirname "$0")/../.." && pwd) || exit 2

if [ -f "$dir/CMakeCache.txt" ]; then
  value=$(sed -n 's/^GRAPHSTORE_SANITIZE:[A-Z]*=//p' "$dir/CMakeCache.txt")
  if [ "$value" != thread ]; then
    echo "$me: refusing $dir: GRAPHSTORE_SANITIZE is ${value:-empty}, not thread" >&2
    exit 2
  fi
fi

echo "args $*"
uname -srm
# Configure and build output goes to logs in the build dir, so stdout stays
# the raw lines a measurement file quotes.
mkdir -p "$dir" || exit 2
if ! cmake -S "$root" -B "$dir" -G Ninja -DCMAKE_BUILD_TYPE=Debug -DGRAPHSTORE_SANITIZE=thread \
    > "$dir/tsan-configure.log" 2>&1; then
  tail -n 30 "$dir/tsan-configure.log"
  echo "FAIL configure $dir"
  exit 1
fi
if ! cmake --build "$dir" -j2 > "$dir/tsan-build.log" 2>&1; then
  tail -n 30 "$dir/tsan-build.log"
  echo "FAIL build $dir"
  exit 1
fi
"$dir/tools/crash/graphstore_crash" info || exit 1

log=$dir/ctest-tsan.log
# M-004-S4-dsru_measurementsRawFiles is excluded because it is
# self-referential: it checks the measurement file that is this script's own
# stdout, which is still half-written while this run is going. It still runs
# in the normal Debug/ASan suite and in CI.
TSAN_OPTIONS=halt_on_error=1 ctest --test-dir "$dir" --output-on-failure --timeout 1800 \
  -E '^M-004-S4-dsru_measurementsRawFiles$' > "$log" 2>&1
status=$?
grep -E 'tests passed|Total Test time' "$log"
# --output-on-failure only prints the output of failing tests, so warnings are
# counted in LastTest.log, which holds the output of every test. Each test's
# section starts with an "<i>/<n> Test: <name>" line; the section of the TSan
# canary is skipped because its seeded race is expected.
warnings=$(awk '
  /^[0-9]+\/[0-9]+ Test: / { canary = ($3 == "M_002_S3_dsru_tsan_canary") }
  !canary && /WARNING: ThreadSanitizer/ { n++ }
  END { print n + 0 }
' "$dir/Testing/Temporary/LastTest.log")
echo "tsan_warnings=$warnings"
if [ "$status" -ne 0 ] || [ "$warnings" -ne 0 ]; then
  exit 1
fi
exit 0
