include(GoogleTest)

# In-process tests of a follower handle whose store took a shipped install
# that rebuilds no graph, of the lock file retry, of the checks a shipped
# batch passes before the store changes and of the per-record sync of a
# shipped batch. ctest names carry the M11F_ prefix.
add_executable(m11_followup_tests
  broken_graph_test.cpp
  lock_retry_test.cpp
  shipped_check_test.cpp
  shipped_sync_test.cpp
)
target_link_libraries(m11_followup_tests PRIVATE graphstore_db GTest::gtest_main)
graphstore_target_warnings(m11_followup_tests)
gtest_discover_tests(m11_followup_tests TEST_PREFIX M11F_)

# In-process tests of follower and leader servers against a scripted or
# silent leader: connect and greeting bounds, connected only after the first
# frame, a broken follower handle, and one snapshot copy per leader.
add_executable(m11_followup_server_tests server_followup_test.cpp)
target_link_libraries(m11_followup_server_tests PRIVATE graphstore_server_core GTest::gtest_main)
target_compile_definitions(m11_followup_server_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data")
graphstore_target_warnings(m11_followup_server_tests)
gtest_discover_tests(m11_followup_server_tests TEST_PREFIX M11F_ DISCOVERY_TIMEOUT 60)

# A shell load on a store that has <store>.replica is refused naming the
# marker and leaves the store as it was. Runs sh -c '<script>' sh G D R with
# G the graphstore binary, D the test's own work dir (removed and recreated
# first) and R the repo root.
add_test(NAME M11F_shellLoadOnReplica
  COMMAND sh -c [=[
G=$1; D=$2; R=$3
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
S="$D/store.gsdb"
"$G" load "$S" "$R/tests/data/small_users.txt" > "$D/out" 2> "$D/err" < /dev/null ||
  { cat "$D/out" "$D/err"; echo "FAIL load"; exit 1; }
"$G" generate "$D/other.txt" --users 5 --friendships 2 --seed 1 > "$D/out" 2> "$D/err" ||
  { cat "$D/err"; echo "FAIL generate"; exit 1; }
: > "$S.replica" || { echo "FAIL marker"; exit 1; }
printf 'load %s --replace\n' "$D/other.txt" | "$G" shell "$S" > "$D/out" 2> "$D/err"; rc=$?
echo "--- stdout"; cat "$D/out"; echo "--- stderr"; cat "$D/err"
[ "$rc" -eq 1 ] || { echo "FAIL shell load on a replica store: exit $rc, want 1"; exit 1; }
grep -q -F -- "error load: load: refused: $S.replica" "$D/err" ||
  { echo "FAIL stderr does not name $S.replica"; exit 1; }
"$G" stats "$S" > "$D/out" 2> "$D/err" < /dev/null || { cat "$D/err"; echo "FAIL stats"; exit 1; }
sed -n 1p "$D/out" | grep -qE '^stats users=9 friend_records=14 ' ||
  { cat "$D/out"; echo "FAIL the store changed"; exit 1; }
echo "M11F-shellLoadOnReplica PASS"
]=] sh $<TARGET_FILE:graphstore> ${CMAKE_CURRENT_BINARY_DIR}/M11F_shellLoadOnReplica
    ${PROJECT_SOURCE_DIR}
)
set_tests_properties(M11F_shellLoadOnReplica PROPERTIES
  TIMEOUT 120
  PASS_REGULAR_EXPRESSION "M11F-shellLoadOnReplica PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# graphstore_server without --follow-host on a store that has
# <store>.replica exits 2 naming the marker before it listens; with
# --follow-host it starts. Runs sh -c '<script>' sh G V D R with V the
# graphstore_server binary.
add_test(NAME M11F_serverRefusesReplicaStore
  COMMAND sh -c [=[
G=$1; V=$2; D=$3; R=$4
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
S="$D/store.gsdb"
"$G" load "$S" "$R/tests/data/small_users.txt" > "$D/out" 2> "$D/err" < /dev/null ||
  { cat "$D/out" "$D/err"; echo "FAIL load"; exit 1; }
: > "$S.replica" || { echo "FAIL marker"; exit 1; }
# post: server pid $pid gone within 10 s, else stopped with SIGTERM and FAIL
bounded() {
  i=0
  while [ "$i" -lt 100 ] && kill -0 "$pid" 2> /dev/null; do sleep 0.1; i=$((i + 1)); done
  if kill -0 "$pid" 2> /dev/null; then
    kill -TERM "$pid"; wait "$pid"; cat "$D/sout" "$D/serr"; echo "FAIL $1"; exit 1
  fi
}
"$V" "$S" --port 0 > "$D/sout" 2> "$D/serr" < /dev/null &
pid=$!
bounded "graphstore_server started on a follower store without --follow-host"
wait "$pid"; rc=$?
echo "--- stdout"; cat "$D/sout"; echo "--- stderr"; cat "$D/serr"
[ "$rc" -eq 2 ] || { echo "FAIL exit $rc, want 2"; exit 1; }
grep -q -F -- "$S.replica" "$D/serr" || { echo "FAIL stderr does not name $S.replica"; exit 1; }
if grep -q '^listening' "$D/sout"; then echo "FAIL it listened"; exit 1; fi
"$V" "$S" --port 0 --follow-host 127.0.0.1 --follow-port 1 > "$D/sout" 2> "$D/serr" < /dev/null &
pid=$!
i=0
while [ "$i" -lt 100 ] && ! grep -q '^listening' "$D/sout"; do sleep 0.1; i=$((i + 1)); done
grep -q '^listening' "$D/sout" ||
  { kill -TERM "$pid"; wait "$pid"; cat "$D/serr"; echo "FAIL a follower did not start"; exit 1; }
kill -TERM "$pid"
bounded "the follower did not stop on SIGTERM"
wait "$pid" || { cat "$D/serr"; echo "FAIL the follower exit was not 0"; exit 1; }
echo "M11F-serverRefusesReplicaStore PASS"
]=] sh $<TARGET_FILE:graphstore> $<TARGET_FILE:graphstore_server>
    ${CMAKE_CURRENT_BINARY_DIR}/M11F_serverRefusesReplicaStore ${PROJECT_SOURCE_DIR}
)
set_tests_properties(M11F_serverRefusesReplicaStore PROPERTIES
  TIMEOUT 120
  PASS_REGULAR_EXPRESSION "M11F-serverRefusesReplicaStore PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# graphstore_server --checkpoint-records C sets the store's checkpoint
# threshold: with C=2 the third write checkpoints first, so the running
# leader's log holds fewer bytes than without the flag after the same three
# writes; 0, a value above 2^32 and a non-number exit 2. Runs sh -c
# '<script>' sh G V C D R with C the graphstore_client binary.
add_test(NAME M11F_serverCheckpointRecordsFlag
  COMMAND sh -c [=[
G=$1; V=$2; C=$3; D=$4; R=$5
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
for bad in 0 4294967297 x; do
  "$V" "$D/none.gsdb" --checkpoint-records "$bad" > "$D/out" 2> "$D/err" < /dev/null; rc=$?
  [ "$rc" -eq 2 ] || { cat "$D/err"; echo "FAIL --checkpoint-records $bad: exit $rc, want 2"; exit 1; }
done
# post: the log size of store $1 after three add-user writes through a
#       server started on it with the remaining arguments, in size
three_writes() {
  S=$1; shift
  "$G" load "$S" "$R/tests/data/small_users.txt" > "$D/out" 2> "$D/err" < /dev/null ||
    { cat "$D/err"; echo "FAIL load"; exit 1; }
  "$V" "$S" --port 0 "$@" > "$D/sout" 2> "$D/serr" < /dev/null &
  pid=$!
  i=0
  while [ "$i" -lt 100 ] && ! grep -q '^listening' "$D/sout"; do sleep 0.1; i=$((i + 1)); done
  port=$(sed -n 's/^listening host=[0-9.]* port=\([0-9][0-9]*\) .*/\1/p' "$D/sout")
  [ -n "$port" ] || { kill -TERM "$pid"; wait "$pid"; cat "$D/serr"; echo "FAIL no listening line"; exit 1; }
  for n in 1 2 3; do
    "$C" --port "$port" add-user Ck "$n" 1990 90210 > "$D/out" 2> "$D/err" ||
      { kill -TERM "$pid"; wait "$pid"; cat "$D/err"; echo "FAIL add-user $n"; exit 1; }
  done
  size=$(wc -c < "$S.wal" | tr -d ' ')
  kill -TERM "$pid"
  wait "$pid" || { cat "$D/serr"; echo "FAIL server exit"; exit 1; }
}
three_writes "$D/default.gsdb"
plain=$size
three_writes "$D/two.gsdb" --checkpoint-records 2
small=$size
echo "wal bytes default=$plain checkpoint_records_2=$small"
[ "$small" -lt "$plain" ] || { echo "FAIL --checkpoint-records 2 did not checkpoint"; exit 1; }
echo "M11F-checkpointRecordsFlag PASS"
]=] sh $<TARGET_FILE:graphstore> $<TARGET_FILE:graphstore_server>
    $<TARGET_FILE:graphstore_client> ${CMAKE_CURRENT_BINARY_DIR}/M11F_serverCheckpointRecordsFlag
    ${PROJECT_SOURCE_DIR}
)
set_tests_properties(M11F_serverCheckpointRecordsFlag PROPERTIES
  TIMEOUT 120
  PASS_REGULAR_EXPRESSION "M11F-checkpointRecordsFlag PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# Short repl_kill9_loop.sh runs that check what each round proves: with
# --kill follower the restarted follower caught up against the running
# leader with snapshots=0; with --kill leader every round line shows
# follower_lsn at most leader_lsn and not_in_leader=0, and round 2, whose
# writer stops before the kill, runs the full check. Runs sh -c
# '<script>' sh B D R K C with B the build dir, K the --kill value and C
# the check.
function(graphstore_m11f_kill9 name role check)
  add_test(NAME ${name}
    COMMAND sh -c [=[
B=$1; D=$2; R=$3; K=$4; C=$5
rm -rf -- "$D" "$D.out" "$D.err" || { echo "FAIL setup"; exit 1; }
sh "$R/tools/server/repl_kill9_loop.sh" "$B" "$D" --kill "$K" --rounds 2 --seed 7 \
  --writers 2 --users 40 --friendships 60 > "$D.out" 2> "$D.err"; rc=$?
cat "$D.out"
[ "$rc" -eq 0 ] || { cat "$D.err"; echo "FAIL repl_kill9_loop.sh exit $rc, want 0"; exit 1; }
if [ "$C" = streams ]; then
  # The leader must run with a checkpoint threshold no round reaches, so
  # snapshots=0 does not depend on how fast the machine writes.
  grep -q '^info leader_checkpoint_records=1000000$' "$D.out" ||
    { echo "FAIL no info leader_checkpoint_records=1000000 line"; exit 1; }
  n=$(grep -c "^round [0-9]*/2 killed=follower .* missing=0 diverged=0 snapshots=0$" "$D.out")
else
  n=$(awk '/^round [0-9]*\/2 killed=leader .* missing=0 diverged=0 / {
    for (i = 1; i <= NF; i++) { split($i, kv, "="); v[kv[1]] = kv[2] }
    if (v["not_in_leader"] == "0" && v["follower_lsn"] != "" &&
        v["follower_lsn"] + 0 <= v["leader_lsn"] + 0) n++ }
    END { print n + 0 }' "$D.out")
  # Round 2 stops the writer before the kill, so the full comparison runs.
  grep -q "^round 2/2 killed=leader .* follower_lsn=\([0-9][0-9]*\) leader_lsn=\1 .* check=full$" \
    "$D.out" || { echo "FAIL round 2 did not run the full check with equal LSNs"; exit 1; }
fi
[ "$n" -eq 2 ] || { echo "FAIL $n of 2 round lines pass the $C check"; exit 1; }
echo "M11F-kill9-$C PASS"
]=] sh ${PROJECT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/${name} ${PROJECT_SOURCE_DIR}
      ${role} ${check}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 600
    PASS_REGULAR_EXPRESSION "M11F-kill9-${check} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()
graphstore_m11f_kill9(M11F_replKill9FollowerStreams follower streams)
graphstore_m11f_kill9(M11F_replKill9LeaderCrashCheck leader crash)
