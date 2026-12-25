# Real-program smokes for the index tools. Each test runs sh -c '<script>' sh
# H L D S with H the graphstore_crash binary, L the graphstore_lookup binary,
# D the test's own work dir under this build dir (removed and recreated
# first) and S the repo tools dir holding crash/kill9_loop.sh and
# lookup/lookup_time.sh. A passing script ends with a '<id> PASS' line; a
# failed check prints a line starting with FAIL.

set(index_tools_scripts ${PROJECT_SOURCE_DIR}/tools)

function(graphstore_index_tools_test name script)
  add_test(NAME ${name}
    COMMAND sh -c "${script}" sh
      $<TARGET_FILE:graphstore_crash>
      $<TARGET_FILE:graphstore_lookup>
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${index_tools_scripts}
  )
  set_tests_properties(${name} PROPERTIES TIMEOUT 300)
endfunction()

# M-003-S1-jjoa: 5 kill -9 rounds, every round line ends with index=ok after
# recovery_us, then SUMMARY rounds=5.
graphstore_index_tools_test(M_003_S1_jjoa_bplx_kill9IndexSmoke [=[
H=$1; D=$3; S=$4
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
sh "$S/crash/kill9_loop.sh" "$H" "$D/w" 5 20261225 8 > "$D/out.txt" 2>&1
rc=$?
cat "$D/out.txt"
[ "$rc" -eq 0 ] || { echo "FAIL kill9_loop exit $rc"; exit 1; }
all=$(grep -c '^round ' "$D/out.txt")
[ "$all" -eq 5 ] || { echo "FAIL round lines: $all"; exit 1; }
ok=$(grep -cE '^round [1-5]/5 delay=[0-9.]+s verify confirmed=[0-9]+ .* recovery_us=[0-9]+ index=ok( index_rebuilt=[01])?$' "$D/out.txt")
[ "$ok" -eq 5 ] || { echo "FAIL round lines ending with index=ok after recovery_us: $ok"; exit 1; }
summaries=$(grep -cE '^SUMMARY rounds=5 ' "$D/out.txt")
[ "$summaries" -eq 1 ] || { echo "FAIL summary lines: $summaries"; exit 1; }
echo "M-003-S1-jjoa PASS"
]=])
set_tests_properties(M_003_S1_jjoa_bplx_kill9IndexSmoke PROPERTIES
  PASS_REGULAR_EXPRESSION "M-003-S1-jjoa PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# M-003-S2-jjoa: 300 users, 900 friendships, 20 lookups, seed 7: args,
# machine, info and loaded lines, six lookup lines, three agree lines, exit 0.
graphstore_index_tools_test(M_003_S2_jjoa_bplx_lookupTimeSmoke [=[
L=$2; D=$3; S=$4
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
sh "$S/lookup/lookup_time.sh" "$L" "$D/w" 300 900 20 7 > "$D/out.txt" 2>&1
rc=$?
cat "$D/out.txt"
[ "$rc" -eq 0 ] || { echo "FAIL lookup_time exit $rc"; exit 1; }
first=$(sed -n 1p "$D/out.txt")
[ "$first" = "args $L $D/w 300 900 20 7" ] || { echo "FAIL first line: $first"; exit 1; }
grep -qxF "$(uname -srm)" "$D/out.txt" || { echo "FAIL no uname -srm line"; exit 1; }
if [ "$(uname -s)" = Darwin ]; then
  for key in hw.model machdep.cpu.brand_string hw.memsize; do
    grep -qxF "$(sysctl -n "$key")" "$D/out.txt" || { echo "FAIL no $key line"; exit 1; }
  done
  grep -qxF "$(sw_vers -productVersion)" "$D/out.txt" || { echo "FAIL no sw_vers line"; exit 1; }
fi
for key in compiler build_type sanitizers ndebug; do
  grep -qE "^info $key=." "$D/out.txt" || { echo "FAIL no info $key line"; exit 1; }
done
loaded=$(grep -cE '^loaded users=300 friendships=900 friend_records=1800 data_pages=[0-9]+ index_pages=[0-9]+ index_rebuilt=[01]$' "$D/out.txt")
[ "$loaded" -eq 1 ] || { echo "FAIL loaded lines: $loaded"; exit 1; }
lookups=$(grep -c '^lookup ' "$D/out.txt")
[ "$lookups" -eq 6 ] || { echo "FAIL lookup lines: $lookups"; exit 1; }
v() { printf '%s\n' "$line" | tr ' ' '\n' | sed -n "s/^$1=//p"; }
for k in findUser friendsOf isFriend; do
  for p in index scan; do
    line=$(grep -E "^lookup kind=$k path=$p n=20 min_ns=[0-9]+ median_ns=[0-9]+ p99_ns=[0-9]+ max_ns=[0-9]+ total_ns=[0-9]+ data_reads=[0-9]+ index_reads=[0-9]+ hash=[^ ]+$" "$D/out.txt")
    [ "$(printf '%s\n' "$line" | grep -c .)" -eq 1 ] || { echo "FAIL lookup kind=$k path=$p lines: $line"; exit 1; }
    mn=$(v min_ns); md=$(v median_ns); p99=$(v p99_ns); mx=$(v max_ns); tot=$(v total_ns)
    [ "$mn" -le "$md" ] && [ "$md" -le "$p99" ] && [ "$p99" -le "$mx" ] && [ "$mx" -le "$tot" ] ||
      { echo "FAIL kind=$k path=$p not min<=median<=p99<=max<=total: $line"; exit 1; }
    case $p in
      index) hash_index=$(v hash) ;;
      scan) hash_scan=$(v hash) ;;
    esac
  done
  [ "$hash_index" = "$hash_scan" ] || { echo "FAIL kind=$k hash index=$hash_index scan=$hash_scan"; exit 1; }
  agree=$(grep -cxF "agree kind=$k equal=1" "$D/out.txt")
  [ "$agree" -eq 1 ] || { echo "FAIL agree kind=$k equal=1 lines: $agree"; exit 1; }
done
agrees=$(grep -c '^agree ' "$D/out.txt")
[ "$agrees" -eq 3 ] || { echo "FAIL agree lines: $agrees"; exit 1; }
echo "M-003-S2-jjoa PASS"
]=])
set_tests_properties(M_003_S2_jjoa_bplx_lookupTimeSmoke PROPERTIES
  PASS_REGULAR_EXPRESSION "M-003-S2-jjoa PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# M-003-S3-jjoa: 50 users and 0 friendships print friendsOf lines for both
# paths and agree kind=friendsOf equal=1, exit 0.
graphstore_index_tools_test(M_003_S3_jjoa_bplx_lookupNoFriendships [=[
L=$2; D=$3; S=$4
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
sh "$S/lookup/lookup_time.sh" "$L" "$D/w" 50 0 20 7 > "$D/out.txt" 2>&1
rc=$?
cat "$D/out.txt"
[ "$rc" -eq 0 ] || { echo "FAIL lookup_time exit $rc"; exit 1; }
grep -qE '^loaded users=50 friendships=0 friend_records=0 ' "$D/out.txt" || { echo "FAIL no loaded users=50 friendships=0 line"; exit 1; }
for p in index scan; do
  n=$(grep -cE "^lookup kind=friendsOf path=$p n=20 min_ns=[0-9]+ median_ns=[0-9]+ p99_ns=[0-9]+ max_ns=[0-9]+ total_ns=[0-9]+ data_reads=[0-9]+ index_reads=[0-9]+ hash=[^ ]+$" "$D/out.txt")
  [ "$n" -eq 1 ] || { echo "FAIL friendsOf path=$p lines: $n"; exit 1; }
done
grep -qxF 'agree kind=friendsOf equal=1' "$D/out.txt" || { echo "FAIL no agree kind=friendsOf equal=1"; exit 1; }
echo "M-003-S3-jjoa PASS"
]=])
set_tests_properties(M_003_S3_jjoa_bplx_lookupNoFriendships PROPERTIES
  PASS_REGULAR_EXPRESSION "M-003-S3-jjoa PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# M-003-S4-jjoa: one byte flipped inside index page 1 of store.gsdb.idx makes
# verify exit 1 with MISMATCH index naming store.gsdb.idx and the page, and
# no verify line. Its expected output holds MISMATCH, so only FAIL fails it.
graphstore_index_tools_test(M_003_S4_jjoa_bplx_damagedIndexPageFailsVerify [=[
H=$1; D=$3
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
"$H" write "$D" --seed 11 --max-ops 20 || { echo "FAIL write exit $?"; exit 1; }
idx="$D/store.gsdb.idx"
[ -f "$idx" ] || { echo "FAIL no $idx after write"; exit 1; }
size=$(wc -c < "$idx")
[ "$size" -gt 5000 ] || { echo "FAIL $idx holds $size bytes, offset 5000 is outside it"; exit 1; }
old=$(od -An -tu1 -j 5000 -N 1 "$idx" | tr -d ' ')
new=$(( (old + 1) % 256 ))
printf "\\$(printf '%03o' "$new")" | dd of="$idx" bs=1 seek=5000 count=1 conv=notrunc 2> /dev/null || { echo "FAIL dd"; exit 1; }
[ "$(od -An -tu1 -j 5000 -N 1 "$idx" | tr -d ' ')" = "$new" ] || { echo "FAIL byte at offset 5000 not flipped"; exit 1; }
"$H" verify "$D" > "$D/verify.txt" 2>&1
rc=$?
cat "$D/verify.txt"
[ "$rc" -eq 1 ] || { echo "FAIL verify exit $rc, expected 1"; exit 1; }
line=$(grep 'MISMATCH index' "$D/verify.txt")
[ -n "$line" ] || { echo "FAIL no MISMATCH index line"; exit 1; }
printf '%s\n' "$line" | grep -qF 'store.gsdb.idx' || { echo "FAIL MISMATCH index line does not name store.gsdb.idx"; exit 1; }
printf '%s\n' "$line" | grep -q 'page' || { echo "FAIL MISMATCH index line does not name the page"; exit 1; }
if grep -q '^verify ' "$D/verify.txt"; then echo "FAIL verify line printed"; exit 1; fi
echo "M-003-S4-jjoa PASS"
]=])
set_tests_properties(M_003_S4_jjoa_bplx_damagedIndexPageFailsVerify PROPERTIES
  PASS_REGULAR_EXPRESSION "M-003-S4-jjoa PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# M-003-S5-jjoa: lookup_time.sh refuses a workdir holding a file and leaves
# it unchanged; graphstore_lookup with a missing or non-numeric argument
# prints usage and exits 2.
graphstore_index_tools_test(M_003_S5_jjoa_bplx_lookupRefusesBadInput [=[
L=$2; D=$3; S=$4
rm -rf -- "$D" && mkdir -p -- "$D/w" || { echo "FAIL setup"; exit 1; }
printf 'keep\n' > "$D/w/keep.txt"
sh "$S/lookup/lookup_time.sh" "$L" "$D/w" 10 5 5 7 > "$D/t.out" 2> "$D/t.err"
rc=$?
cat "$D/t.out" "$D/t.err"
[ "$rc" -eq 2 ] || { echo "FAIL lookup_time exit $rc, expected 2"; exit 1; }
grep -qF "lookup_time.sh: refusing non-empty workdir $D/w" "$D/t.err" || { echo "FAIL lookup_time stderr does not name $D/w"; exit 1; }
[ "$(ls -A -- "$D/w")" = keep.txt ] || { echo "FAIL lookup_time.sh changed the entries of $D/w"; exit 1; }
[ "$(cat "$D/w/keep.txt")" = keep ] || { echo "FAIL lookup_time.sh changed keep.txt"; exit 1; }
n=0
check() {
  n=$((n + 1))
  "$L" "$@" > "$D/l$n.txt" 2>&1
  rc=$?
  cat "$D/l$n.txt"
  [ "$rc" -eq 2 ] || { echo "FAIL graphstore_lookup $* exit $rc, expected 2"; exit 1; }
  grep -q 'usage' "$D/l$n.txt" || { echo "FAIL graphstore_lookup $* printed no usage"; exit 1; }
}
check
check "$D/x" --users 10 --friendships 5 --lookups 5
check "$D/x" --users 10 --friendships 5 --lookups 5 --seed
check "$D/x" --users ten --friendships 5 --lookups 5 --seed 7
check "$D/x" --users 10 --friendships 5 --lookups 5x --seed 7
echo "M-003-S5-jjoa PASS"
]=])
set_tests_properties(M_003_S5_jjoa_bplx_lookupRefusesBadInput PROPERTIES
  PASS_REGULAR_EXPRESSION "M-003-S5-jjoa PASS"
  FAIL_REGULAR_EXPRESSION "FAIL|MISMATCH")

# M-003-S6-jjoa: the locked tests/crash ctests M_003_S5 to M_003_S10 still
# pass with the extra verify fields. RUN_SERIAL keeps them from sharing their
# work dirs with a parallel run of the same tests.
add_test(NAME M_003_S6_jjoa_bplx_lockedCrashSmokesKeepPassing
  COMMAND sh -c [=[
"$1" --test-dir "$2" -R '^M_003_S([5-9]|10)_rzxd_' --no-tests=error --output-on-failure > "$3.txt" 2>&1
rc=$?
cat "$3.txt"
[ "$rc" -eq 0 ] || { echo "FAIL locked crash ctests exit $rc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 6$' "$3.txt" || { echo "FAIL not 6 of 6 locked crash ctests passed"; exit 1; }
echo "M-003-S6-jjoa PASS"
]=] sh
    ${CMAKE_CTEST_COMMAND}
    ${CMAKE_BINARY_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/M_003_S6_jjoa_bplx_lockedCrashSmokesKeepPassing
)
set_tests_properties(M_003_S6_jjoa_bplx_lockedCrashSmokesKeepPassing PROPERTIES
  TIMEOUT 300
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M-003-S6-jjoa PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")
