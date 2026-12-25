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
