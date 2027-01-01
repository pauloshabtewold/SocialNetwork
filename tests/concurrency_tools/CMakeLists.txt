# Real-program smokes for the concurrency tools. Each test runs
# sh -c '<script>' sh H R D S with H the graphstore_crash binary, R the
# graphstore_read_threads binary, D the test's own work dir under this build
# dir (removed and recreated first) and S the repo tools dir. A passing script
# ends with a '<id> PASS' line; a failed check prints a line starting with
# FAIL. Every script also fails when its captured output holds
# ThreadSanitizer, so in a TSan build these smokes are live TSan runs.

set(concurrency_tools_scripts ${PROJECT_SOURCE_DIR}/tools)

function(graphstore_concurrency_tools_test name id script)
  add_test(NAME ${name}
    COMMAND sh -c "${script}" sh
      $<TARGET_FILE:graphstore_crash>
      $<TARGET_FILE:graphstore_read_threads>
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${concurrency_tools_scripts}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 300
    PASS_REGULAR_EXPRESSION "${id} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()

# M-003-S1-dsru: read_threads_time.sh with 300 users, 900 friendships, 300
# lookups, seed 7: args, machine and info lines before the loaded line, four
# read lines, three scale lines, agree equal=1, exit 0.
graphstore_concurrency_tools_test(M-003-S1-dsru_readThreadsTimeSmoke M-003-S1-dsru [=[
R=$2; D=$3; S=$4
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
out="$D/run.out"
sh "$S/lookup/read_threads_time.sh" "$R" "$D/w" 300 900 300 7 > "$out" 2>&1
rc=$?
cat "$out"
if grep -q ThreadSanitizer "$out"; then echo "FAIL ThreadSanitizer report in output"; exit 1; fi
[ "$rc" -eq 0 ] || { echo "FAIL read_threads_time exit $rc"; exit 1; }
first=$(sed -n 1p "$out")
[ "$first" = "args $R $D/w 300 900 300 7" ] || { echo "FAIL first line: $first"; exit 1; }
loaded=$(grep -cE '^loaded users=300 friendships=900 friend_records=1800 data_pages=[0-9]+ index_pages=[0-9]+ index_rebuilt=[01]$' "$out")
[ "$loaded" -eq 1 ] || { echo "FAIL loaded lines: $loaded"; exit 1; }
[ "$(grep -c '^loaded ' "$out")" -eq 1 ] || { echo "FAIL more than one loaded line"; exit 1; }
loaded_no=$(grep -n '^loaded ' "$out" | cut -d: -f1)
before_loaded() {
  n=$(grep -n -x -F -- "$1" "$out" | sed -n 1p | cut -d: -f1)
  [ -n "$n" ] || { echo "FAIL no line '$1' ($2)"; exit 1; }
  [ "$n" -lt "$loaded_no" ] || { echo "FAIL line '$1' ($2) at $n is not before the loaded line $loaded_no"; exit 1; }
}
before_loaded "$(uname -srm)" "uname -srm"
if [ "$(uname -s)" = Darwin ]; then
  for key in hw.ncpu hw.perflevel0.physicalcpu hw.perflevel1.physicalcpu; do
    if val=$(sysctl -n "$key" 2> /dev/null) && [ -n "$val" ]; then
      before_loaded "$val" "$key"
    fi
  done
else
  before_loaded "$(nproc)" "nproc"
fi
for key in compiler build_type sanitizers ndebug; do
  n=$(grep -nE "^info $key=." "$out" | sed -n 1p | cut -d: -f1)
  [ -n "$n" ] || { echo "FAIL no info $key line"; exit 1; }
  [ "$n" -lt "$loaded_no" ] || { echo "FAIL info $key line is not before the loaded line"; exit 1; }
done
reads=$(grep -c '^read ' "$out")
[ "$reads" -eq 4 ] || { echo "FAIL read lines: $reads"; exit 1; }
v() { printf '%s\n' "$line" | tr ' ' '\n' | sed -n "s/^$1=//p"; }
for T in 1 2 4 8; do
  line=$(grep -E "^read threads=$T lookups=300 wall_ns=[0-9]+ lookups_per_sec=[0-9]+ min_ns=[0-9]+ median_ns=[0-9]+ p99_ns=[0-9]+ max_ns=[0-9]+ data_reads=[0-9]+ index_reads=[0-9]+ hash=[^ ]+$" "$out")
  [ "$(printf '%s\n' "$line" | grep -c .)" -eq 1 ] || { echo "FAIL read threads=$T lines: $line"; exit 1; }
  mn=$(v min_ns); md=$(v median_ns); p99=$(v p99_ns); mx=$(v max_ns)
  [ "$mn" -le "$md" ] && [ "$md" -le "$p99" ] && [ "$p99" -le "$mx" ] ||
    { echo "FAIL threads=$T not min<=median<=p99<=max: $line"; exit 1; }
  wall=$(v wall_ns); q=$(v lookups_per_sec)
  [ "$wall" -gt 0 ] || { echo "FAIL threads=$T wall_ns=0"; exit 1; }
  [ "$q" -eq $((300 * 1000000000 / wall)) ] || { echo "FAIL threads=$T lookups_per_sec=$q is not 300*1000000000/$wall"; exit 1; }
  eval "q$T=\$q"
  eval "h$T=\$(v hash)"
done
scales=$(grep -c '^scale ' "$out")
[ "$scales" -eq 3 ] || { echo "FAIL scale lines: $scales"; exit 1; }
for T in 2 4 8; do
  line=$(grep -xE "scale threads=$T permille=[0-9]+" "$out")
  [ "$(printf '%s\n' "$line" | grep -c .)" -eq 1 ] || { echo "FAIL scale threads=$T lines: $line"; exit 1; }
  eval "qt=\$q$T"
  [ "$(v permille)" -eq $((qt * 1000 / q1)) ] || { echo "FAIL scale threads=$T permille is not $qt*1000/$q1: $line"; exit 1; }
done
[ "$h1" = "$h2" ] && [ "$h1" = "$h4" ] && [ "$h1" = "$h8" ] || { echo "FAIL hashes differ: $h1 $h2 $h4 $h8"; exit 1; }
[ "$(grep -c '^agree ' "$out")" -eq 1 ] || { echo "FAIL agree lines"; exit 1; }
grep -qxF 'agree equal=1' "$out" || { echo "FAIL no agree equal=1 line"; exit 1; }
echo "M-003-S1-dsru PASS"
]=])

# M-003-S2-dsru: kill9_threads_loop.sh, 5 rounds, 2 writers, 2 readers: 5
# round lines ending in index=ok after recovery_us, one SUMMARY rounds=5
# writers=2 readers=2 line, exit 0.
graphstore_concurrency_tools_test(M-003-S2-dsru_kill9ThreadsSmoke M-003-S2-dsru [=[
H=$1; D=$3; S=$4
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
out="$D/run.out"
sh "$S/crash/kill9_threads_loop.sh" "$H" "$D/w" 5 20261225 8 2 2 > "$out" 2>&1
rc=$?
cat "$out"
if grep -q ThreadSanitizer "$out"; then echo "FAIL ThreadSanitizer report in output"; exit 1; fi
[ "$rc" -eq 0 ] || { echo "FAIL kill9_threads_loop exit $rc"; exit 1; }
first=$(sed -n 1p "$out")
[ "$first" = "args $H $D/w 5 20261225 8 2 2" ] || { echo "FAIL first line: $first"; exit 1; }
all=$(grep -c '^round ' "$out")
[ "$all" -eq 5 ] || { echo "FAIL round lines: $all"; exit 1; }
ok=$(grep -cE '^round [1-5]/5 delay=[0-9.]+s verify-threads writers=2 confirmed=[0-9]+ .* recovery_us=[0-9]+ index=ok( index_rebuilt=[01])?$' "$out")
[ "$ok" -eq 5 ] || { echo "FAIL round lines ending with index=ok after recovery_us: $ok"; exit 1; }
summaries=$(grep -cE '^SUMMARY rounds=5 writers=2 readers=2 ' "$out")
[ "$summaries" -eq 1 ] || { echo "FAIL summary lines: $summaries"; exit 1; }
echo "M-003-S2-dsru PASS"
]=])

# M-003-S3-dsru: write-threads with 3 writers, 2 readers and --max-ops 60
# exits 0 with reads above 0; verify-threads then exits 0 with inflight=0.
graphstore_concurrency_tools_test(M-003-S3-dsru_writeThreadsSmoke M-003-S3-dsru [=[
H=$1; D=$3
rm -rf -- "$D" && mkdir -p -- "$D/w" || { echo "FAIL setup"; exit 1; }
"$H" write-threads "$D/w" --seed 31 --writers 3 --readers 2 --max-ops 60 > "$D/write.out" 2>&1
rc=$?
cat "$D/write.out"
if grep -q ThreadSanitizer "$D/write.out"; then echo "FAIL ThreadSanitizer report in write-threads output"; exit 1; fi
[ "$rc" -eq 0 ] || { echo "FAIL write-threads exit $rc"; exit 1; }
line=$(grep -E '^write-threads writers=3 readers=2 confirmed=[0-9]+ reads=[0-9]+ verify_index_runs=[0-9]+$' "$D/write.out")
[ "$(printf '%s\n' "$line" | grep -c .)" -eq 1 ] || { echo "FAIL write-threads lines: $line"; exit 1; }
reads=$(printf '%s\n' "$line" | tr ' ' '\n' | sed -n 's/^reads=//p')
[ "$reads" -gt 0 ] || { echo "FAIL reads=$reads, expected above 0"; exit 1; }
"$H" verify-threads "$D/w" --writers 3 > "$D/verify.out" 2>&1
rc=$?
cat "$D/verify.out"
if grep -q ThreadSanitizer "$D/verify.out"; then echo "FAIL ThreadSanitizer report in verify-threads output"; exit 1; fi
[ "$rc" -eq 0 ] || { echo "FAIL verify-threads exit $rc"; exit 1; }
n=$(grep -cE '^verify-threads writers=3 confirmed=[0-9]+ inflight=0 .* index=ok' "$D/verify.out")
[ "$n" -eq 1 ] || { echo "FAIL verify-threads lines with inflight=0 and index=ok: $n"; exit 1; }
echo "M-003-S3-dsru PASS"
]=])

# M-003-S4-dsru: write-threads with 1 writer and 0 readers verifies with
# verify-threads; graphstore_crash write and verify keep the single ops.log in
# the milestone 4 format.
graphstore_concurrency_tools_test(M-003-S4-dsru_singleWriterAndOpsLogFormat M-003-S4-dsru [=[
H=$1; D=$3
rm -rf -- "$D" && mkdir -p -- "$D/t" "$D/s" || { echo "FAIL setup"; exit 1; }
"$H" write-threads "$D/t" --seed 41 --writers 1 --readers 0 --max-ops 30 > "$D/wt.out" 2>&1
rc=$?
cat "$D/wt.out"
[ "$rc" -eq 0 ] || { echo "FAIL write-threads exit $rc"; exit 1; }
[ "$(cat "$D/t/writers")" = 1 ] || { echo "FAIL writers file does not hold 1"; exit 1; }
[ -f "$D/t/ops-0.log" ] || { echo "FAIL no ops-0.log"; exit 1; }
"$H" verify-threads "$D/t" --writers 1 > "$D/vt.out" 2>&1
rc=$?
cat "$D/vt.out"
[ "$rc" -eq 0 ] || { echo "FAIL verify-threads exit $rc"; exit 1; }
grep -qE '^verify-threads writers=1 confirmed=[0-9]+ inflight=0 .* index=ok' "$D/vt.out" || { echo "FAIL no verify-threads writers=1 inflight=0 index=ok line"; exit 1; }
"$H" write "$D/s" --seed 11 --max-ops 20 > "$D/w.out" 2>&1
rc=$?
cat "$D/w.out"
[ "$rc" -eq 0 ] || { echo "FAIL write exit $rc"; exit 1; }
[ -f "$D/s/ops.log" ] || { echo "FAIL write made no ops.log"; exit 1; }
for f in ops-0.log writers; do
  [ ! -e "$D/s/$f" ] || { echo "FAIL write made $f"; exit 1; }
done
bad=$(grep -cvE '^(A [0-9]+ (U [0-9]+ [0-9]+ [0-9]+ [^ ]+|F[+-] [0-9]+ [0-9]+)|C [0-9]+)$' "$D/s/ops.log")
[ "$bad" -eq 0 ] || { echo "FAIL ops.log lines outside the milestone 4 format: $bad"; exit 1; }
c=$(grep -c '^C ' "$D/s/ops.log")
[ "$c" -eq 20 ] || { echo "FAIL ops.log C lines: $c, expected 20"; exit 1; }
"$H" verify "$D/s" > "$D/v.out" 2>&1
rc=$?
cat "$D/v.out"
[ "$rc" -eq 0 ] || { echo "FAIL verify exit $rc"; exit 1; }
grep -qE '^verify confirmed=20 inflight=none resolved=none ' "$D/v.out" || { echo "FAIL no verify confirmed=20 inflight=none line"; exit 1; }
if grep -q ThreadSanitizer "$D"/*.out; then echo "FAIL ThreadSanitizer report in output"; exit 1; fi
echo "M-003-S4-dsru PASS"
]=])

# Shared shell helpers for S5 and S6, prepended to their scripts: replay
# ops-1.log of a 3-writer run into the set of friendships writer 1 holds,
# the next free seq of the log, and a writer-1 pair (a + b) mod 3 == 1 below
# the store's user count that the store does not hold.
set(concurrency_tools_ops1_helpers [=[
held_pairs() {
  awk '$1 == "A" { k[$2] = $3; p[$2] = $4 " " $5 }
       ($1 == "C") || ($1 == "R" && $3 == "applied") {
         if (k[$2] == "F+") h[p[$2]] = 1; else if (k[$2] == "F-") delete h[p[$2]] }
       END { for (x in h) print x }' "$1" | sort
}
next_seq() {
  awk '$2 + 0 > m { m = $2 + 0 } END { print m + 1 }' "$1"
}
absent_pair() {
  held_pairs "$1" > "$D/held.txt"
  awk -v U="$2" 'NR == FNR { h[$0] = 1; next }
       END { for (a = 0; a < U; a++) for (b = a + 1; b < U; b++)
               if ((a + b) % 3 == 1 && !((a " " b) in h)) { print a " " b; exit } }' "$D/held.txt" /dev/null
}
]=])

# M-003-S5-dsru: an A line for a friendship add never applied resolves absent
# (R <seq> absent appended) and an A line for a change the store holds
# resolves applied, both with exit 0.
set(concurrency_tools_s5 [=[
H=$1; D=$3; W=$D/w
rm -rf -- "$D" && mkdir -p -- "$W" || { echo "FAIL setup"; exit 1; }
"$H" write-threads "$W" --seed 51 --writers 3 --readers 0 --max-ops 200 > "$D/write.out" 2>&1 || { cat "$D/write.out"; echo "FAIL write-threads exit"; exit 1; }
"$H" verify-threads "$W" --writers 3 > "$D/v0.out" 2>&1
rc=$?
cat "$D/v0.out"
[ "$rc" -eq 0 ] || { echo "FAIL first verify-threads exit $rc"; exit 1; }
users=$(tr ' ' '\n' < "$D/v0.out" | sed -n 's/^users=//p' | sed -n 1p)
[ -n "$users" ] || { echo "FAIL no users= in verify-threads line"; exit 1; }
L=$W/ops-1.log
[ -f "$L" ] || { echo "FAIL no ops-1.log"; exit 1; }
absent=$(absent_pair "$L" "$users")
[ -n "$absent" ] || { echo "FAIL setup no writer-1 pair absent from the store"; exit 1; }
seq=$(next_seq "$L")
printf 'A %s F+ %s\n' "$seq" "$absent" >> "$L"
"$H" verify-threads "$W" --writers 3 > "$D/v1.out" 2>&1
rc=$?
cat "$D/v1.out"
[ "$rc" -eq 0 ] || { echo "FAIL verify-threads exit $rc on the absent attempt"; exit 1; }
last=$(sed -n '$p' "$L")
[ "$last" = "R $seq absent" ] || { echo "FAIL last ops-1.log line '$last', expected 'R $seq absent'"; exit 1; }
held=$(held_pairs "$L" | sed -n 1p)
[ -n "$held" ] || { echo "FAIL setup no friendship held by writer 1"; exit 1; }
seq2=$(next_seq "$L")
printf 'A %s F+ %s\n' "$seq2" "$held" >> "$L"
"$H" verify-threads "$W" --writers 3 > "$D/v2.out" 2>&1
rc=$?
cat "$D/v2.out"
[ "$rc" -eq 0 ] || { echo "FAIL verify-threads exit $rc on the applied attempt"; exit 1; }
last=$(sed -n '$p' "$L")
[ "$last" = "R $seq2 applied" ] || { echo "FAIL last ops-1.log line '$last', expected 'R $seq2 applied'"; exit 1; }
if grep -q ThreadSanitizer "$D"/*.out; then echo "FAIL ThreadSanitizer report in output"; exit 1; fi
echo "M-003-S5-dsru PASS"
]=])
graphstore_concurrency_tools_test(M-003-S5-dsru_pendingAttemptsResolve M-003-S5-dsru
  "${concurrency_tools_ops1_helpers}${concurrency_tools_s5}")

# M-003-S6-dsru: a C line for a friendship add never applied makes
# verify-threads print MISMATCH naming that seq and exit 1. Its expected
# output holds MISMATCH, so only FAIL fails it.
set(concurrency_tools_s6 [=[
H=$1; D=$3; W=$D/w
rm -rf -- "$D" && mkdir -p -- "$W" || { echo "FAIL setup"; exit 1; }
"$H" write-threads "$W" --seed 61 --writers 3 --readers 0 --max-ops 200 > "$D/write.out" 2>&1 || { cat "$D/write.out"; echo "FAIL write-threads exit"; exit 1; }
"$H" verify-threads "$W" --writers 3 > "$D/v0.out" 2>&1
rc=$?
cat "$D/v0.out"
[ "$rc" -eq 0 ] || { echo "FAIL first verify-threads exit $rc"; exit 1; }
users=$(tr ' ' '\n' < "$D/v0.out" | sed -n 's/^users=//p' | sed -n 1p)
[ -n "$users" ] || { echo "FAIL no users= in verify-threads line"; exit 1; }
L=$W/ops-1.log
[ -f "$L" ] || { echo "FAIL no ops-1.log"; exit 1; }
absent=$(absent_pair "$L" "$users")
[ -n "$absent" ] || { echo "FAIL setup no writer-1 pair absent from the store"; exit 1; }
seq=$(next_seq "$L")
printf 'A %s F+ %s\nC %s\n' "$seq" "$absent" "$seq" >> "$L"
"$H" verify-threads "$W" --writers 3 > "$D/v1.out" 2>&1
rc=$?
cat "$D/v1.out"
if grep -q ThreadSanitizer "$D"/*.out; then echo "FAIL ThreadSanitizer report in output"; exit 1; fi
[ "$rc" -eq 1 ] || { echo "FAIL verify-threads exit $rc, expected 1"; exit 1; }
grep -E '^MISMATCH' "$D/v1.out" | grep -qE "(^|[^0-9])$seq([^0-9]|\$)" || { echo "FAIL no MISMATCH line naming seq $seq"; exit 1; }
echo "M-003-S6-dsru PASS"
]=])
graphstore_concurrency_tools_test(M-003-S6-dsru_confirmedLossMismatch M-003-S6-dsru
  "${concurrency_tools_ops1_helpers}${concurrency_tools_s6}")

# M-003-S7-dsru: bad arguments print usage and exit 2; read_threads_time.sh
# refuses a non-empty workdir; --writers 2 on a dir written with 3 writers
# exits 2 naming 3 and changes no file.
graphstore_concurrency_tools_test(M-003-S7-dsru_badInputRefused M-003-S7-dsru [=[
H=$1; R=$2; D=$3; S=$4
rm -rf -- "$D" && mkdir -p -- "$D/w" "$D/g" || { echo "FAIL setup"; exit 1; }
n=0
usage_check() {
  n=$((n + 1))
  "$@" > "$D/u$n.out" 2>&1
  rc=$?
  cat "$D/u$n.out"
  [ "$rc" -eq 2 ] || { echo "FAIL $* exit $rc, expected 2"; exit 1; }
  grep -q 'usage' "$D/u$n.out" || { echo "FAIL $* printed no usage"; exit 1; }
}
usage_check "$R"
usage_check "$R" "$D/x" --users 10 --friendships 5 --lookups 5
usage_check "$R" "$D/x" --users 10 --friendships 5 --lookups 5 --seed
usage_check "$R" "$D/x" --users ten --friendships 5 --lookups 5 --seed 7
usage_check "$R" "$D/x" --users 10 --friendships 5 --lookups 5x --seed 7
usage_check "$H" write-threads "$D/z0" --seed 1 --writers 0 --readers 0
usage_check "$H" write-threads "$D/z9" --seed 1 --writers 9 --readers 0
usage_check sh "$S/crash/kill9_threads_loop.sh" "$H" "$D/k" 1 7 8 2
printf 'keep\n' > "$D/w/keep.txt"
sh "$S/lookup/read_threads_time.sh" "$R" "$D/w" 10 5 5 7 > "$D/t.out" 2> "$D/t.err"
rc=$?
cat "$D/t.out" "$D/t.err"
[ "$rc" -eq 2 ] || { echo "FAIL read_threads_time exit $rc, expected 2"; exit 1; }
grep -qF "read_threads_time.sh: refusing non-empty workdir $D/w" "$D/t.err" || { echo "FAIL read_threads_time stderr does not name $D/w"; exit 1; }
[ "$(ls -A -- "$D/w")" = keep.txt ] || { echo "FAIL read_threads_time.sh changed the entries of $D/w"; exit 1; }
[ "$(cat "$D/w/keep.txt")" = keep ] || { echo "FAIL read_threads_time.sh changed keep.txt"; exit 1; }
G=$D/g
"$H" write-threads "$G" --seed 71 --writers 3 --readers 0 --max-ops 20 > "$D/g0.out" 2>&1
rc=$?
cat "$D/g0.out"
[ "$rc" -eq 0 ] || { echo "FAIL write-threads --writers 3 exit $rc"; exit 1; }
[ "$(cat "$G/writers")" = 3 ] || { echo "FAIL writers file does not hold 3"; exit 1; }
snap() { (cd "$G" && ls -A && find . -type f | sort | while IFS= read -r f; do cksum "$f"; done); }
before=$(snap)
"$H" write-threads "$G" --seed 71 --writers 2 --readers 0 --max-ops 20 > "$D/g1.out" 2> "$D/g1.err"
rc=$?
cat "$D/g1.out" "$D/g1.err"
[ "$rc" -eq 2 ] || { echo "FAIL write-threads --writers 2 exit $rc, expected 2"; exit 1; }
grep -qF "error: $G was written with --writers 3, got 2" "$D/g1.err" || { echo "FAIL write-threads error does not name the recorded 3"; exit 1; }
[ "$(snap)" = "$before" ] || { echo "FAIL write-threads --writers 2 changed files in $G"; exit 1; }
"$H" verify-threads "$G" --writers 2 > "$D/g2.out" 2> "$D/g2.err"
rc=$?
cat "$D/g2.out" "$D/g2.err"
[ "$rc" -eq 2 ] || { echo "FAIL verify-threads --writers 2 exit $rc, expected 2"; exit 1; }
grep -qF "error: $G was written with --writers 3, got 2" "$D/g2.err" || { echo "FAIL verify-threads error does not name the recorded 3"; exit 1; }
[ "$(snap)" = "$before" ] || { echo "FAIL verify-threads --writers 2 changed files in $G"; exit 1; }
if grep -q ThreadSanitizer "$D"/*.out "$D"/*.err; then echo "FAIL ThreadSanitizer report in output"; exit 1; fi
echo "M-003-S7-dsru PASS"
]=])

# M-003-S8-dsru: tsan_suite.sh refuses a build dir whose CMakeCache.txt holds
# GRAPHSTORE_SANITIZE address, names the dir and the value, exits 2 and
# leaves the dir untouched.
graphstore_concurrency_tools_test(M-003-S8-dsru_tsanSuiteRefusesNonThreadBuild M-003-S8-dsru [=[
D=$3; S=$4; B=$D/b
rm -rf -- "$D" && mkdir -p -- "$B" || { echo "FAIL setup"; exit 1; }
printf 'GRAPHSTORE_SANITIZE:STRING=address\n' > "$B/CMakeCache.txt"
snap() { (cd "$B" && ls -A && cksum CMakeCache.txt); }
before=$(snap)
sh "$S/ci/tsan_suite.sh" "$B" > "$D/run.out" 2> "$D/run.err"
rc=$?
cat "$D/run.out" "$D/run.err"
if grep -q ThreadSanitizer "$D/run.out" "$D/run.err"; then echo "FAIL ThreadSanitizer report in output"; exit 1; fi
[ "$rc" -eq 2 ] || { echo "FAIL tsan_suite exit $rc, expected 2"; exit 1; }
grep -qF "tsan_suite.sh: refusing $B: GRAPHSTORE_SANITIZE is address, not thread" "$D/run.err" || { echo "FAIL refusal does not name $B and address"; exit 1; }
[ "$(snap)" = "$before" ] || { echo "FAIL tsan_suite.sh changed $B"; exit 1; }
echo "M-003-S8-dsru PASS"
]=])

# M-003-S9-dsru: the locked tests/crash smokes and the M-003 tests/index_tools
# smokes pass unchanged. RUN_SERIAL keeps them from sharing their work dirs
# with a parallel run of the same tests.
add_test(NAME M-003-S9-dsru_lockedCrashAndIndexToolsSmokesKeepPassing
  COMMAND sh -c [=[
"$1" --test-dir "$2" -R '^(M_003_S([5-9]|10)_rzxd_|M_003_S[1-6]_jjoa_)' --no-tests=error --output-on-failure > "$3.txt" 2>&1
rc=$?
cat "$3.txt"
if grep -q ThreadSanitizer "$3.txt"; then echo "FAIL ThreadSanitizer report in output"; exit 1; fi
[ "$rc" -eq 0 ] || { echo "FAIL locked crash and index_tools ctests exit $rc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 12$' "$3.txt" || { echo "FAIL not 12 of 12 locked crash and index_tools ctests passed"; exit 1; }
echo "M-003-S9-dsru PASS"
]=] sh
    ${CMAKE_CTEST_COMMAND}
    ${CMAKE_BINARY_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/M-003-S9-dsru_lockedCrashAndIndexToolsSmokesKeepPassing
)
set_tests_properties(M-003-S9-dsru_lockedCrashAndIndexToolsSmokesKeepPassing PROPERTIES
  TIMEOUT 600
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M-003-S9-dsru PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")
