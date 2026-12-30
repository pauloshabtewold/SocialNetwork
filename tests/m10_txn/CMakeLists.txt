include(GoogleTest)

# In-process tests of log groups (WalGroup), DurableStore::applyBatch
# (TxnStore), Transaction (TxnNetwork) and transactions over the server
# (TxnServer); ctest names carry the M10_ prefix.
add_executable(m10_txn_tests
  wal_group_test.cpp
  txn_store_test.cpp
  txn_network_test.cpp
  txn_server_test.cpp
)
target_link_libraries(m10_txn_tests PRIVATE graphstore_server_core GTest::gtest_main)
graphstore_target_warnings(m10_txn_tests)
gtest_discover_tests(m10_txn_tests TEST_PREFIX M10_)

# Real-program smokes for transactions in graphstore shell. Each test runs
# sh -c '<script>' sh G D R with G the graphstore binary, D the test's own
# work dir under this build dir (removed and recreated first) and R the repo
# root. A passing script ends with a '<id> PASS' line; a failed check prints
# a line starting with FAIL.
function(graphstore_m10_smoke name id script)
  add_test(NAME ${name}
    COMMAND sh -c "${graphstore_m10_prelude}${script}" sh
      $<TARGET_FILE:graphstore>
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${PROJECT_SOURCE_DIR}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 300
    PASS_REGULAR_EXPRESSION "${id} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()

# Shared shell helpers, prepended to every smoke script.
#   run IN P [args]  runs P with stdin from file IN, stdout and stderr in
#                    $D/out and $D/err, bounded to 60 s (then kill -9 and
#                    FAIL); sets rc
#   shell TEXT       writes TEXT (printf format) to $D/in and runs
#                    graphstore shell on $S with it
set(graphstore_m10_prelude [=[
G=$1; D=$2; R=$3
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
S="$D/store.gsdb"
trap '' PIPE
show() { echo "--- stdout"; cat "$D/out" 2>/dev/null; echo "--- stderr"; cat "$D/err" 2>/dev/null; }
fail() { echo "FAIL $*"; show; exit 1; }
run() {
  run_in=$1; shift
  "$@" < "$run_in" > "$D/out" 2> "$D/err" &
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
shell() { printf "$1" > "$D/in"; run "$D/in" "$G" shell "$S"; }
want_rc() { [ "$rc" -eq "$1" ] || fail "$2: exit $rc, want $1"; }
want_out() {
  wo_got=$(cat "$D/out")
  [ "$wo_got" = "$1" ] || fail "$2: stdout '$wo_got', want '$1'"
}
want_err() { grep -q -F -- "$1" "$D/err" || fail "$2: stderr lacks '$1'"; }
want_no_err() { [ ! -s "$D/err" ] || fail "$1: stderr not empty"; }
load() { run /dev/null "$G" load "$S" "$R/tests/data/small_users.txt"; want_rc 0 load; }
]=])

# M-002-S2-dpvz normal: graphstore shell reads begin, two add-user lines, an
# add-friend line between the new users and commit; it prints 'transaction
# begun', the three queued lines and 'committed changes=3', and graphstore
# friends then lists the friendship.
graphstore_m10_smoke(M10_shellCommit_M-002-S2-dpvz M-002-S2-dpvz [=[
load
shell 'begin\nadd-user Zed Quill 1990 90210\nadd-user Yan Ott 2000 12345\nadd-friend 9 10\ncommit\nquit\n'
want_rc 0 "shell transaction"
want_out "transaction begun
queued add-user id=9
queued add-user id=10
queued add-friend a=9 b=10
committed changes=3" "shell transaction"
want_no_err "shell transaction"
run /dev/null "$G" friends "$S" 9; want_rc 0 "friends 9"
want_out "friends id=9 path=index count=1 ids=10" "friends 9"
run /dev/null "$G" stats "$S"; want_rc 0 "stats"
sed -n 1p "$D/out" | grep -qE '^stats users=11 friend_records=16 ' || fail "stats after the commit"
echo "M-002-S2-dpvz PASS"
]=])

# M-002-S9-dpvz error: begin inside an open transaction, commit with none
# open and rollback with none open are each refused with 'begin: a
# transaction is already open', 'commit: no open transaction' or 'rollback:
# no open transaction' (code 2, which TxnServer reads per line; a shell
# session with a failed line exits 1, the shared code of tools/cli/README.md);
# a queued add-friend naming an unknown user prints the error the direct
# add-friend prints and is not queued.
graphstore_m10_smoke(M10_shellRefusals_M-002-S9-dpvz M-002-S9-dpvz [=[
load
shell 'begin\nbegin\nrollback\nquit\n'
want_rc 1 "begin twice"
want_out "transaction begun
rolled back changes=0" "begin twice"
want_err "begin: a transaction is already open" "begin twice"
shell 'commit\nquit\n'
want_rc 1 "commit with none open"
want_out "" "commit with none open"
want_err "commit: no open transaction" "commit with none open"
shell 'rollback\nquit\n'
want_rc 1 "rollback with none open"
want_out "" "rollback with none open"
want_err "rollback: no open transaction" "rollback with none open"

shell 'add-friend 0 99\nquit\n'
want_rc 1 "direct add-friend of an unknown user"
[ -s "$D/err" ] || fail "direct add-friend of an unknown user: stderr empty"
cp "$D/err" "$D/direct.err"
shell 'begin\nadd-friend 0 99\ncommit\nquit\n'
want_rc 1 "queued add-friend of an unknown user"
want_out "transaction begun
committed changes=0" "queued add-friend of an unknown user"
cmp -s "$D/err" "$D/direct.err" || { echo "--- direct stderr"; cat "$D/direct.err"; fail "queued add-friend stderr differs from the direct one"; }
run /dev/null "$G" stats "$S"; want_rc 0 "stats"
sed -n 1p "$D/out" | grep -qE '^stats users=9 friend_records=14 ' || fail "stats after the refusals"
echo "M-002-S9-dpvz PASS"
]=])

# M-002-S4-dpvz edge: a short txn_kill9_loop.sh run, 3 rounds of kill -9
# during transaction commits, finds every round with partial=0 and lost=0.
set(m10_kill9_dir ${CMAKE_CURRENT_BINARY_DIR}/M10_txnKill9Loop)
add_test(NAME M10_txnKill9Loop_M-002-S4-dpvz
  COMMAND sh -c [=[
B=$1; D=$2; R=$3
rm -rf -- "$D" || { echo "FAIL setup"; exit 1; }
sh "$R/tools/txn_crash/txn_kill9_loop.sh" "$B" "$D" --rounds 3 --seed 10 --users 40 \
  --friendships 60 --txn-users 3 --txn-friendships 4 > "$D.out" 2> "$D.err"; rc=$?
cat "$D.out" "$D.err"
[ "$rc" -eq 0 ] || { echo "FAIL txn_kill9_loop.sh exit $rc, want 0"; exit 1; }
[ "$(grep -c '^round ' "$D.out")" -eq 3 ] || { echo "FAIL not 3 round lines"; exit 1; }
grep -qE '^SUMMARY rounds=3 partial=0 lost=0 max_group_records=[0-9]+$' "$D.out" ||
  { echo "FAIL no SUMMARY rounds=3 partial=0 lost=0 line"; exit 1; }
echo "M-002-S4-dpvz PASS"
]=] sh ${PROJECT_BINARY_DIR} ${m10_kill9_dir} ${PROJECT_SOURCE_DIR}
)
set_tests_properties(M10_txnKill9Loop_M-002-S4-dpvz PROPERTIES
  TIMEOUT 600
  PASS_REGULAR_EXPRESSION "M-002-S4-dpvz PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# M-002-S10-dpvz normal: docs/measurements/m10-kill9-txn.txt holds an args
# line, round lines with partial=0 lost=0 and a SUMMARY line whose rounds
# equal the round lines and whose max_group_records is at least 2.
add_test(NAME M10_docs_kill9Txn_M-002-S10-dpvz
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/m10_docs_test.cmake
)
