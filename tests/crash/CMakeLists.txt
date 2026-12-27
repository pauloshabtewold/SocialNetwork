# kill -9 crash harness smokes for M-003. Each test runs sh -c '<script>' sh
# H D S with H the graphstore_crash binary, D the test's own work dir under
# this build dir (removed and recreated first) and S the tools/crash source
# dir holding kill9_loop.sh and recovery_time.sh. A failed check prints a
# line starting with FAIL, which FAIL_REGULAR_EXPRESSION turns into a failure
# because a PASS_REGULAR_EXPRESSION test ignores the exit code.

set(crash_scripts ${PROJECT_SOURCE_DIR}/tools/crash)

function(graphstore_crash_test name script)
  add_test(NAME ${name}
    COMMAND sh -c "${script}" sh
      $<TARGET_FILE:graphstore_crash>
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${crash_scripts}
  )
  set_tests_properties(${name} PROPERTIES TIMEOUT 300)
endfunction()

# M-003-S5-rzxd: 5 kill -9 rounds, 5 round lines, then SUMMARY, exit 0.
graphstore_crash_test(M_003_S5_rzxd_kill9Smoke [=[
H=$1; D=$2; S=$3
rm -rf "$D" && mkdir -p "$D" || { echo "FAIL setup"; exit 1; }
sh "$S/kill9_loop.sh" "$H" "$D/w" 5 20261225 8 > "$D/out.txt" 2>&1
rc=$?
cat "$D/out.txt"
[ "$rc" -eq 0 ] || { echo "FAIL kill9_loop exit $rc"; exit 1; }
first=$(sed -n 1p "$D/out.txt")
[ "$first" = "args $H $D/w 5 20261225 8" ] || { echo "FAIL first line: $first"; exit 1; }
rounds=$(grep -cE '^round [1-5]/5 delay=[0-9.]+s verify confirmed=[0-9]+ inflight=[^ ]+ resolved=(applied|absent|none) users=[0-9]+ friendships=[0-9]+ .*recovery_us=[0-9]+' "$D/out.txt")
[ "$rounds" -eq 5 ] || { echo "FAIL round lines: $rounds"; exit 1; }
summaries=$(grep -cE '^SUMMARY rounds=5 confirmed=[0-9]+ inflight_rounds=[0-9]+ applied=[0-9]+ absent=[0-9]+ recovery_us_min=[0-9]+ recovery_us_median=[0-9]+ recovery_us_max=[0-9]+' "$D/out.txt")
[ "$summaries" -eq 1 ] || { echo "FAIL summary lines: $summaries"; exit 1; }
exit 0
]=])
set_tests_properties(M_003_S5_rzxd_kill9Smoke PROPERTIES
  PASS_REGULAR_EXPRESSION "SUMMARY rounds=5"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# M-003-S6-rzxd: a confirmed self friendship that was never made makes
# verify exit 1 with MISMATCH seq=21.
graphstore_crash_test(M_003_S6_rzxd_verifyDetectsLoss [=[
H=$1; D=$2
rm -rf "$D" && mkdir -p "$D" || { echo "setup failed"; exit 1; }
"$H" write "$D" --seed 11 --max-ops 20 || { echo "write exited $?"; exit 1; }
printf 'A 21 F+ 0 0\nC 21\n' >> "$D/ops.log"
"$H" verify "$D" > "$D/verify.txt" 2>&1
rc=$?
cat "$D/verify.txt"
if [ "$rc" -eq 1 ] && grep -q 'MISMATCH seq=21' "$D/verify.txt"; then
  echo "S6 PASS"
else
  echo "verify exited $rc without MISMATCH seq=21"
  exit 1
fi
]=])
set_tests_properties(M_003_S6_rzxd_verifyDetectsLoss PROPERTIES
  PASS_REGULAR_EXPRESSION "S6 PASS")

# M-003-S7-rzxd: 20 ops, 1 repeat, machine lines and one recovery line with
# wal_records=20.
graphstore_crash_test(M_003_S7_rzxd_recoveryTimeSmoke [=[
H=$1; D=$2; S=$3
rm -rf "$D" && mkdir -p "$D" || { echo "FAIL setup"; exit 1; }
sh "$S/recovery_time.sh" "$H" "$D/w" 20 1 > "$D/out.txt" 2>&1
rc=$?
cat "$D/out.txt"
[ "$rc" -eq 0 ] || { echo "FAIL recovery_time exit $rc"; exit 1; }
first=$(sed -n 1p "$D/out.txt")
[ "$first" = "args $H $D/w 20 1" ] || { echo "FAIL first line: $first"; exit 1; }
grep -qxF "$(uname -srm)" "$D/out.txt" || { echo "FAIL no uname -srm line"; exit 1; }
if [ "$(uname -s)" = Darwin ]; then
  grep -qxF "$(sysctl -n hw.model)" "$D/out.txt" || { echo "FAIL no hw.model line"; exit 1; }
  grep -qxF "$(sw_vers -productVersion)" "$D/out.txt" || { echo "FAIL no sw_vers line"; exit 1; }
fi
repeats=$(grep -cE '^repeat 1 verify confirmed=20 .*wal_records=20 .*recovery_us=[0-9]+' "$D/out.txt")
[ "$repeats" -eq 1 ] || { echo "FAIL repeat lines: $repeats"; exit 1; }
exit 0
]=])
set_tests_properties(M_003_S7_rzxd_recoveryTimeSmoke PROPERTIES
  PASS_REGULAR_EXPRESSION "repeat 1 verify confirmed=20 .*wal_records=20 "
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# M-003-S8-rzxd: an unresolved trailing attempt stops the writer with exit 3;
# a torn final line is cut by verify.
graphstore_crash_test(M_003_S8_rzxd_unresolvedAttemptAndTornLine [=[
H=$1; D=$2
rm -rf "$D" && mkdir -p "$D" || { echo "FAIL setup"; exit 1; }
"$H" write "$D" --seed 7 --max-ops 5 || { echo "FAIL first write exit $?"; exit 1; }
cp "$D/ops.log" "$D/ops.ok" || { echo "FAIL copy ops.log"; exit 1; }
printf 'A 6 F+ 0 1\n' >> "$D/ops.log"
"$H" write "$D" --seed 7 > "$D/write.out" 2> "$D/write.err"
rc=$?
cat "$D/write.out" "$D/write.err"
[ "$rc" -eq 3 ] || { echo "FAIL unresolved write exit $rc"; exit 1; }
grep -q 'unresolved attempt 6' "$D/write.err" || { echo "FAIL stderr lacks unresolved attempt 6"; exit 1; }
cp "$D/ops.ok" "$D/ops.log" || { echo "FAIL restore ops.log"; exit 1; }
printf 'A 6 F' >> "$D/ops.log"
"$H" verify "$D" > "$D/verify.txt" 2>&1
rc=$?
cat "$D/verify.txt"
[ "$rc" -eq 0 ] || { echo "FAIL torn verify exit $rc"; exit 1; }
grep -q 'inflight=none' "$D/verify.txt" || { echo "FAIL verify lacks inflight=none"; exit 1; }
cmp "$D/ops.log" "$D/ops.ok" || { echo "FAIL torn line not cut"; exit 1; }
echo "S8 PASS"
]=])
set_tests_properties(M_003_S8_rzxd_unresolvedAttemptAndTornLine PROPERTIES
  PASS_REGULAR_EXPRESSION "S8 PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# M-003-S9-rzxd: both scripts refuse a work dir holding a file and leave it
# untouched.
graphstore_crash_test(M_003_S9_rzxd_scriptsRefuseNonEmptyWorkdir [=[
H=$1; D=$2; S=$3
rm -rf "$D" && mkdir -p "$D/w" || { echo "FAIL setup"; exit 1; }
printf 'keep\n' > "$D/w/keep.txt"
check_dir() {
  [ "$(ls -A "$D/w")" = keep.txt ] || { echo "FAIL $1 changed the entries of $D/w"; exit 1; }
  [ "$(cat "$D/w/keep.txt")" = keep ] || { echo "FAIL $1 changed keep.txt"; exit 1; }
}
sh "$S/kill9_loop.sh" "$H" "$D/w" 1 > "$D/k.out" 2> "$D/k.err"
rc=$?
cat "$D/k.out" "$D/k.err"
[ "$rc" -eq 2 ] || { echo "FAIL kill9_loop exit $rc"; exit 1; }
grep -qF "kill9_loop.sh: refusing non-empty workdir $D/w" "$D/k.err" || { echo "FAIL kill9_loop stderr"; exit 1; }
check_dir kill9_loop.sh
sh "$S/recovery_time.sh" "$H" "$D/w" 1 1 > "$D/r.out" 2> "$D/r.err"
rc=$?
cat "$D/r.out" "$D/r.err"
[ "$rc" -eq 2 ] || { echo "FAIL recovery_time exit $rc"; exit 1; }
grep -qF "recovery_time.sh: refusing non-empty workdir $D/w" "$D/r.err" || { echo "FAIL recovery_time stderr"; exit 1; }
check_dir recovery_time.sh
echo "S9 PASS"
]=])
set_tests_properties(M_003_S9_rzxd_scriptsRefuseNonEmptyWorkdir PROPERTIES
  PASS_REGULAR_EXPRESSION "S9 PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# M-003-S10-rzxd: 0 ops, 1 repeat recovers an empty log.
graphstore_crash_test(M_003_S10_rzxd_recoveryTimeEmptyLog [=[
H=$1; D=$2; S=$3
rm -rf "$D" && mkdir -p "$D" || { echo "FAIL setup"; exit 1; }
sh "$S/recovery_time.sh" "$H" "$D/w" 0 1 > "$D/out.txt" 2>&1
rc=$?
cat "$D/out.txt"
[ "$rc" -eq 0 ] || { echo "FAIL recovery_time exit $rc"; exit 1; }
exit 0
]=])
set_tests_properties(M_003_S10_rzxd_recoveryTimeEmptyLog PROPERTIES
  PASS_REGULAR_EXPRESSION "repeat 1 verify confirmed=0 inflight=none resolved=none users=0 friendships=0 wal_records=0 "
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# D6 row 1: a count flag that is not 1 to 19 decimal digits is a usage error
# (exit 2) and writes nothing; valid counts still run.
graphstore_crash_test(D6_crashRejectsBadCounts [=[
H=$1; D=$2
rm -rf "$D" && mkdir -p "$D" || { echo "FAIL setup"; exit 1; }
for bad in "--max-ops abc" "--max-ops 5x" "--max-ops -1" "--checkpoint-records x" "--checkpoint-records 1e3"; do
  eval "\"\$H\" write \"\$D\" --seed 7 $bad --max-ops 5" > "$D/bad.out" 2>&1
  rc=$?
  [ "$rc" -eq 2 ] || { cat "$D/bad.out"; echo "FAIL write --seed 7 $bad exit $rc"; exit 1; }
done
"$H" write "$D" --seed 7x --max-ops 5 > "$D/bad.out" 2>&1
rc=$?
[ "$rc" -eq 2 ] || { echo "FAIL write --seed 7x exit $rc"; exit 1; }
[ ! -e "$D/ops.log" ] || { echo "FAIL a refused write left ops.log"; exit 1; }
"$H" write "$D" --seed 7 --max-ops 5 || { echo "FAIL valid write exit $?"; exit 1; }
[ "$(grep -c '^C ' "$D/ops.log")" -eq 5 ] || { echo "FAIL valid write did not confirm 5 ops"; exit 1; }
echo "D6 counts PASS"
]=])
set_tests_properties(D6_crashRejectsBadCounts PROPERTIES
  PASS_REGULAR_EXPRESSION "D6 counts PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# D6 row 1: an ops.log that exists but cannot be read stops write and verify
# with exit 4 instead of being read as empty, and the log is left unchanged.
graphstore_crash_test(D6_crashRefusesUnreadableOpsLog [=[
H=$1; D=$2
rm -rf "$D" && mkdir -p "$D" || { echo "FAIL setup"; exit 1; }
if [ "$(id -u)" -eq 0 ]; then echo "D6 unreadable PASS (skipped: root reads any file)"; exit 0; fi
"$H" write "$D" --seed 7 --max-ops 5 || { echo "FAIL first write exit $?"; exit 1; }
cp "$D/ops.log" "$D/ops.ok" || { echo "FAIL copy ops.log"; exit 1; }
chmod 200 "$D/ops.log" || { echo "FAIL chmod"; exit 1; }
"$H" write "$D" --seed 7 --max-ops 1 > "$D/write.out" 2> "$D/write.err"
wrc=$?
"$H" verify "$D" > "$D/verify.out" 2> "$D/verify.err"
vrc=$?
chmod 600 "$D/ops.log"
cat "$D/write.out" "$D/write.err" "$D/verify.out" "$D/verify.err"
[ "$wrc" -eq 4 ] || { echo "FAIL write on unreadable ops.log exit $wrc"; exit 1; }
grep -q "cannot read $D/ops.log" "$D/write.err" || { echo "FAIL write stderr lacks cannot read"; exit 1; }
[ "$vrc" -eq 4 ] || { echo "FAIL verify on unreadable ops.log exit $vrc"; exit 1; }
grep -q "cannot read $D/ops.log" "$D/verify.err" || { echo "FAIL verify stderr lacks cannot read"; exit 1; }
cmp "$D/ops.log" "$D/ops.ok" || { echo "FAIL ops.log changed"; exit 1; }
echo "D6 unreadable PASS"
]=])
set_tests_properties(D6_crashRefusesUnreadableOpsLog PROPERTIES
  PASS_REGULAR_EXPRESSION "D6 unreadable PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# D6 row 1: verify exits 4 when the torn final line cannot be cut, instead of
# passing with the torn line still in ops.log.
graphstore_crash_test(D6_crashVerifyReportsFailedTornCut [=[
H=$1; D=$2
rm -rf "$D" && mkdir -p "$D" || { echo "FAIL setup"; exit 1; }
if [ "$(id -u)" -eq 0 ]; then echo "D6 torn cut PASS (skipped: root writes any file)"; exit 0; fi
"$H" write "$D" --seed 7 --max-ops 5 || { echo "FAIL first write exit $?"; exit 1; }
printf 'A 6 F' >> "$D/ops.log"
chmod 400 "$D/ops.log" || { echo "FAIL chmod"; exit 1; }
"$H" verify "$D" > "$D/verify.out" 2> "$D/verify.err"
rc=$?
chmod 600 "$D/ops.log"
cat "$D/verify.out" "$D/verify.err"
[ "$rc" -eq 4 ] || { echo "FAIL verify with an uncuttable torn line exit $rc"; exit 1; }
grep -q "cannot cut the torn line of $D/ops.log" "$D/verify.err" || { echo "FAIL verify stderr lacks cannot cut"; exit 1; }
echo "D6 torn cut PASS"
]=])
set_tests_properties(D6_crashVerifyReportsFailedTornCut PROPERTIES
  PASS_REGULAR_EXPRESSION "D6 torn cut PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# D6 row 1: a held file that cannot be written stops the writer with exit 4
# at once instead of holding while the driver waits for a file that never
# appears. TIMEOUT 60 bounds the 600 second hold a missed check would start.
graphstore_crash_test(D6_crashHoldReportsFailedWrite [=[
H=$1; D=$2
rm -rf "$D" && mkdir -p "$D/held" || { echo "FAIL setup"; exit 1; }
"$H" write "$D" --seed 7 --hold-after 0 > "$D/write.out" 2> "$D/write.err"
rc=$?
cat "$D/write.out" "$D/write.err"
[ "$rc" -eq 4 ] || { echo "FAIL hold with an unwritable held file exit $rc"; exit 1; }
grep -q "cannot write $D/held" "$D/write.err" || { echo "FAIL stderr lacks cannot write"; exit 1; }
echo "D6 hold PASS"
]=])
set_tests_properties(D6_crashHoldReportsFailedWrite PROPERTIES
  TIMEOUT 60
  PASS_REGULAR_EXPRESSION "D6 hold PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# D6 row 1: an ops-<n>.log that exists but cannot be read stops write-threads
# and verify-threads with exit 4, the store error code single-writer write
# and verify use, and the log is left unchanged.
graphstore_crash_test(D6_crashThreadsRefuseUnreadableOpsLog [=[
H=$1; D=$2
rm -rf "$D" && mkdir -p "$D" || { echo "FAIL setup"; exit 1; }
if [ "$(id -u)" -eq 0 ]; then echo "D6 threads unreadable PASS (skipped: root reads any file)"; exit 0; fi
"$H" write-threads "$D" --seed 7 --writers 2 --readers 0 --max-ops 5 || { echo "FAIL first write-threads exit $?"; exit 1; }
cp "$D/ops-0.log" "$D/ops-0.ok" || { echo "FAIL copy ops-0.log"; exit 1; }
chmod 000 "$D/ops-0.log" || { echo "FAIL chmod"; exit 1; }
"$H" write-threads "$D" --seed 7 --writers 2 --readers 0 --max-ops 1 > "$D/write.out" 2> "$D/write.err"
wrc=$?
"$H" verify-threads "$D" --writers 2 > "$D/verify.out" 2> "$D/verify.err"
vrc=$?
chmod 600 "$D/ops-0.log"
cat "$D/write.out" "$D/write.err" "$D/verify.out" "$D/verify.err"
[ "$wrc" -eq 4 ] || { echo "FAIL write-threads on unreadable ops-0.log exit $wrc"; exit 1; }
grep -q "cannot read $D/ops-0.log" "$D/write.err" || { echo "FAIL write-threads stderr lacks cannot read"; exit 1; }
[ "$vrc" -eq 4 ] || { echo "FAIL verify-threads on unreadable ops-0.log exit $vrc"; exit 1; }
grep -q "cannot read $D/ops-0.log" "$D/verify.err" || { echo "FAIL verify-threads stderr lacks cannot read"; exit 1; }
cmp "$D/ops-0.log" "$D/ops-0.ok" || { echo "FAIL ops-0.log changed"; exit 1; }
echo "D6 threads unreadable PASS"
]=])
set_tests_properties(D6_crashThreadsRefuseUnreadableOpsLog PROPERTIES
  PASS_REGULAR_EXPRESSION "D6 threads unreadable PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")
