include(GoogleTest)

# In-process tests of shipping log records (ReplLog), applying them and
# snapshots on a follower store (ReplFollower) and leader and follower
# servers over loopback (ReplServer); ctest names carry the M11_ prefix.
add_executable(m11_repl_tests
  ship_log_test.cpp
  follower_apply_test.cpp
  repl_server_test.cpp
)
target_link_libraries(m11_repl_tests PRIVATE graphstore_server_core GTest::gtest_main)
target_compile_definitions(m11_repl_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data")
graphstore_target_warnings(m11_repl_tests)
gtest_discover_tests(m11_repl_tests TEST_PREFIX M11_ DISCOVERY_TIMEOUT 60)

# M-003-S6-dpvz error: graphstore add-user on a store that has
# <store>.replica exits 2 naming <store>.replica and leaves the store as it
# was. Runs sh -c '<script>' sh G D R with G the graphstore binary, D the
# test's own work dir (removed and recreated first) and R the repo root.
add_test(NAME M11_addUserOnReplica_M-003-S6-dpvz
  COMMAND sh -c [=[
G=$1; D=$2; R=$3
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
S="$D/store.gsdb"
"$G" load "$S" "$R/tests/data/small_users.txt" > "$D/out" 2> "$D/err" < /dev/null ||
  { cat "$D/out" "$D/err"; echo "FAIL load"; exit 1; }
: > "$S.replica" || { echo "FAIL marker"; exit 1; }
"$G" add-user "$S" Zed Quill 1990 90210 > "$D/out" 2> "$D/err" < /dev/null; rc=$?
echo "--- stdout"; cat "$D/out"; echo "--- stderr"; cat "$D/err"
[ "$rc" -eq 2 ] || { echo "FAIL add-user on a replica store: exit $rc, want 2"; exit 1; }
grep -q -F -- "$S.replica" "$D/err" || { echo "FAIL stderr does not name $S.replica"; exit 1; }
rm -f -- "$S.replica"
"$G" stats "$S" > "$D/out" 2> "$D/err" < /dev/null || { cat "$D/err"; echo "FAIL stats"; exit 1; }
sed -n 1p "$D/out" | grep -qE '^stats users=9 friend_records=14 ' ||
  { cat "$D/out"; echo "FAIL the store changed"; exit 1; }
echo "M-003-S6-dpvz PASS"
]=] sh $<TARGET_FILE:graphstore> ${CMAKE_CURRENT_BINARY_DIR}/M11_addUserOnReplica
    ${PROJECT_SOURCE_DIR}
)
set_tests_properties(M11_addUserOnReplica_M-003-S6-dpvz PROPERTIES
  TIMEOUT 120
  PASS_REGULAR_EXPRESSION "M-003-S6-dpvz PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# Short repl_kill9_loop.sh runs, 2 rounds for each --kill value: every round
# shows missing=0 and diverged=0 and the SUMMARY line counts both rounds.
# M-003-S2-dpvz (follower restarts and catches up) and M-003-S4-dpvz (the
# restarted leader has a new epoch).
function(graphstore_m11_kill9 name id role)
  add_test(NAME ${name}
    COMMAND sh -c [=[
B=$1; D=$2; R=$3; K=$4; ID=$5
rm -rf -- "$D" || { echo "FAIL setup"; exit 1; }
sh "$R/tools/server/repl_kill9_loop.sh" "$B" "$D" --kill "$K" --rounds 2 --seed 11 \
  --writers 2 --users 40 --friendships 60 > "$D.out" 2> "$D.err"; rc=$?
cat "$D.out" "$D.err"
[ "$rc" -eq 0 ] || { echo "FAIL repl_kill9_loop.sh exit $rc, want 0"; exit 1; }
[ "$(grep -c "^round [0-9]*/2 killed=$K .* missing=0 diverged=0 " "$D.out")" -eq 2 ] ||
  { echo "FAIL not 2 round lines with killed=$K missing=0 diverged=0"; exit 1; }
grep -qE '^SUMMARY rounds=2 missing=0 diverged=0 snapshots=[0-9]+$' "$D.out" ||
  { echo "FAIL no SUMMARY rounds=2 missing=0 diverged=0 line"; exit 1; }
echo "$ID PASS"
]=] sh ${PROJECT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/${name} ${PROJECT_SOURCE_DIR}
      ${role} ${id}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 600
    PASS_REGULAR_EXPRESSION "${id} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()
graphstore_m11_kill9(M11_replKill9Follower_M-003-S2-dpvz M-003-S2-dpvz follower)
graphstore_m11_kill9(M11_replKill9Leader_M-003-S4-dpvz M-003-S4-dpvz leader)

# M-003-S8-dpvz normal: the committed kill -9 raw files (m11_docs_test.cmake).
add_test(NAME M11_docs_kill9Repl_M-003-S8-dpvz
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/m11_docs_test.cmake
)

# M-003-S9-dpvz keep: graphstore_server with neither --leader nor
# --follow-host passes every tests/server_tools test, run as a nested ctest.
# RUN_SERIAL keeps it from sharing work dirs with a parallel run of the same
# tests.
add_test(NAME M11_serverToolsKeepPassing_M-003-S9-dpvz
  COMMAND sh -c [=[
ctest=$1; B=$2; D=$3
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
"$ctest" --test-dir "$B/tests/server_tools" --no-tests=error --output-on-failure \
  > "$D/run.txt" 2>&1
rc=$?
sed 's/FAIL/F_AIL/g' "$D/run.txt"
[ "$rc" -eq 0 ] || { echo "FAIL ctest tests/server_tools exit $rc"; exit 1; }
grep -qE '^100% tests passed' "$D/run.txt" ||
  { echo "FAIL ctest tests/server_tools did not pass every test"; exit 1; }
echo "M-003-S9-dpvz PASS"
]=] sh ${CMAKE_CTEST_COMMAND} ${CMAKE_BINARY_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/M11_serverToolsKeepPassing
)
set_tests_properties(M11_serverToolsKeepPassing_M-003-S9-dpvz PROPERTIES
  TIMEOUT 900
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M-003-S9-dpvz PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")
