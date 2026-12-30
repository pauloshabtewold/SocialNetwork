include(GoogleTest)

# In-process tests of the no-create open (NoCreateOpen) and of the server
# idle timeout over loopback (IdleTimeout); ctest names carry the M9_ prefix.
add_executable(m9_hardening_tests no_create_open_test.cpp idle_timeout_test.cpp)
target_link_libraries(m9_hardening_tests PRIVATE graphstore_server_core GTest::gtest_main)
graphstore_target_warnings(m9_hardening_tests)
gtest_discover_tests(m9_hardening_tests TEST_PREFIX M9_)

# Real-program smokes for the missing-store refusal and --idle-timeout. Each
# test runs sh -c '<script>' sh G SV D R with G the graphstore binary, SV the
# graphstore_server binary, D the test's own work dir under this build dir
# (removed and recreated first) and R the repo root. A passing script ends
# with a '<id> PASS' line; a failed check prints a line starting with FAIL.
function(graphstore_m9_smoke name id script)
  add_test(NAME ${name}
    COMMAND sh -c "${graphstore_m9_prelude}${script}" sh
      $<TARGET_FILE:graphstore>
      $<TARGET_FILE:graphstore_server>
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${PROJECT_SOURCE_DIR}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 300
    PASS_REGULAR_EXPRESSION "${id} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()

# Shared shell helpers, prepended to every smoke script.
#   run P [args]   runs P with stdin from /dev/null, stdout and stderr in
#                  $D/out and $D/err, bounded to 60 s (then kill -9 and FAIL);
#                  sets rc
#   want_empty M L fails unless directory M holds no entry at all
set(graphstore_m9_prelude [=[
G=$1; SV=$2; D=$3; R=$4
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
trap '' PIPE
show() { echo "--- stdout"; cat "$D/out" 2>/dev/null; echo "--- stderr"; cat "$D/err" 2>/dev/null; }
fail() { echo "FAIL $*"; show; exit 1; }
run() {
  "$@" < /dev/null > "$D/out" 2> "$D/err" &
  run_p=$!
  run_i=0
  while kill -0 "$run_p" 2>/dev/null; do
    run_i=$((run_i + 1))
    if [ "$run_i" -gt 600 ]; then
      kill -9 "$run_p" 2>/dev/null; wait "$run_p" 2>/dev/null
      fail "$* still running after 60 s"
    fi
    sleep 0.1
  done
  wait "$run_p"; rc=$?
}
want_rc() { [ "$rc" -eq "$1" ] || fail "$2: exit $rc, want $1"; }
want_err_line() { grep -q -x -F -- "$1" "$D/err" || fail "$2: stderr lacks the line '$1'"; }
want_empty() {
  we_left=$(ls -A "$1")
  [ -z "$we_left" ] || fail "$2: $1 holds $(printf '%s' "$we_left" | tr '\n' ' ')"
}
]=])

# M-001-S5-dpvz edge: graphstore shell and graphstore_server on a missing
# store path each exit 4 with '<store>: no store at this path; only load
# creates a store' and leave the directory empty, .lock included.
graphstore_m9_smoke(M9_1S5_missingStoreRefused_M-001-S5-dpvz M-001-S5-dpvz [=[
M="$D/missing"
mkdir -p -- "$M" || fail "mkdir $M"
S="$M/store.gsdb"
run "$G" shell "$S"; want_rc 4 "graphstore shell on a missing store"
want_err_line "$S: no store at this path; only load creates a store" "graphstore shell on a missing store"
want_empty "$M" "graphstore shell on a missing store"
run "$SV" "$S" --port 0; want_rc 4 "graphstore_server on a missing store"
want_err_line "$S: no store at this path; only load creates a store" "graphstore_server on a missing store"
if grep -q '^listening ' "$D/out"; then fail "graphstore_server on a missing store printed a listening line"; fi
want_empty "$M" "graphstore_server on a missing store"
echo "M-001-S5-dpvz PASS"
]=])

# M-001-S6-dpvz error: graphstore_server --idle-timeout abc and
# --idle-timeout 86401 each exit 2 with its usage line (which lists
# --idle-timeout) and print no listening line; --idle-timeout 86400, the
# upper bound, starts and prints the unchanged listening line.
graphstore_m9_smoke(M9_1S6_idleTimeoutFlag_M-001-S6-dpvz M-001-S6-dpvz [=[
S="$D/store.gsdb"
run "$G" load "$S" "$R/tests/data/small_users.txt"; want_rc 0 "load"
for a in abc 86401; do
  run "$SV" "$S" --port 0 --idle-timeout "$a"; want_rc 2 "--idle-timeout $a"
  grep -qE '^usage: .*graphstore_server' "$D/err" || fail "--idle-timeout $a: no usage line on stderr"
  grep -q -F -- '--idle-timeout' "$D/err" || fail "--idle-timeout $a: usage does not list --idle-timeout"
  if grep -q '^listening ' "$D/out"; then fail "--idle-timeout $a: bound a port"; fi
done
"$SV" "$S" --port 0 --idle-timeout 86400 < /dev/null > "$D/out" 2> "$D/err" &
spid=$!
i=0
until grep -q '^listening ' "$D/out" 2>/dev/null && [ -z "$(tail -c 1 "$D/out")" ]; do
  if ! kill -0 "$spid" 2>/dev/null; then
    wait "$spid"; fail "--idle-timeout 86400: server exited $? before its listening line"
  fi
  i=$((i + 1))
  if [ "$i" -gt 600 ]; then
    kill -9 "$spid" 2>/dev/null; wait "$spid" 2>/dev/null
    fail "--idle-timeout 86400: no listening line in 60 s"
  fi
  sleep 0.1
done
line=$(cat "$D/out")
kill -TERM "$spid"
wait "$spid"; src=$?
printf '%s\n' "$line" | grep -qxE 'listening host=127\.0\.0\.1 port=[1-9][0-9]* max_connections=[1-9][0-9]*' ||
  fail "--idle-timeout 86400: stdout before the stop is '$line', want one listening host=H port=P max_connections=N line"
[ "$src" -eq 0 ] || fail "--idle-timeout 86400: exit $src after SIGTERM, want 0"
echo "M-001-S6-dpvz PASS"
]=])

# M-001-S9-dpvz keep: graphstore load on a missing path creates the store,
# and a later stats on it answers for the loaded users.
graphstore_m9_smoke(M9_1S9_loadCreatesStore_M-001-S9-dpvz M-001-S9-dpvz [=[
M="$D/new"
mkdir -p -- "$M" || fail "mkdir $M"
S="$M/store.gsdb"
run "$G" load "$S" "$R/tests/data/small_users.txt"; want_rc 0 "load on a missing path"
[ -f "$S" ] || fail "load on a missing path: no data file at $S"
run "$G" stats "$S"; want_rc 0 "stats after load"
sed -n 1p "$D/out" | grep -qE '^stats users=9 friend_records=14 ' || fail "stats after load"
echo "M-001-S9-dpvz PASS"
]=])
