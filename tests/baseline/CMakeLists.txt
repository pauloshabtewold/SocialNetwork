# Tests for the opt-in baseline bench under tools/baseline (M-003).
#
# Always registered: M7_M003_S2, the cmake -P guard that keeps SQLite out of
# the engine and the default targets, and M7_M003_S6, which checks the
# default configure and the CI workflow for SQLite.
#
# Registered only in a -DGRAPHSTORE_BASELINES=ON build: the shell smokes
# M7_M003_S1, S3, S4 and S5. Each runs sh -c '<script>' sh B D S with B the
# top build dir, D the test's own work dir under this build dir (removed and
# recreated first) and S the repo tools dir. graphstore_baseline and
# graphstore_warm_lookup are found by their build-dir paths,
# B/tools/baseline/graphstore_baseline and B/tools/bench/graphstore_warm_lookup.
# A passing script ends with a '<id> PASS' line; a failed check prints a line
# starting with FAIL. Output of a program that is expected to fail is printed
# through masked, so only this smoke's own checks print FAIL.

# The LINK_LIBRARIES of each guarded target, joined with '|' so the list
# reaches the script as one argument. A guarded target that does not exist
# is passed as MISSING_TARGET, which the guard reports as a failure.
set(baseline_guard_args "")
foreach(guarded graphstore_storage graphstore_db graphstore graphstore_warm_lookup graphstore_open_time)
  if(TARGET ${guarded})
    list(APPEND baseline_guard_args
      "-DLIBS_${guarded}=$<JOIN:$<TARGET_PROPERTY:${guarded},LINK_LIBRARIES>,|>")
  else()
    list(APPEND baseline_guard_args "-DLIBS_${guarded}=MISSING_TARGET")
  endif()
endforeach()

# M-003-S2-pnvy: M7_M003_S2 in the default configure graphstore_storage,
# graphstore_db, graphstore, graphstore_warm_lookup and graphstore_open_time
# list no SQLite in LINK_LIBRARIES, no file under src or tools/bench names
# sqlite3 and the root CMakeLists.txt names SQLite only inside its
# if(GRAPHSTORE_BASELINES) block.
add_test(NAME M7_M003_S2_M-003-S2-pnvy_noSqliteInEngine
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DGUARDED=graphstore_storage|graphstore_db|graphstore|graphstore_warm_lookup|graphstore_open_time
    ${baseline_guard_args}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/sqlite_guard_test.cmake
)
set_tests_properties(M7_M003_S2_M-003-S2-pnvy_noSqliteInEngine PROPERTIES
  PASS_REGULAR_EXPRESSION "M7_M003_S2 PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# M-003-S6-pnvy: the default Debug configure and build and ctest need no
# SQLite and the asan-ubsan, release and tsan CI jobs run unchanged. In a
# configure without GRAPHSTORE_BASELINES the cache holds no SQLite entry;
# .github/workflows/ci.yml names neither SQLite (any case) nor
# GRAPHSTORE_BASELINES.
if(GRAPHSTORE_BASELINES)
  set(baseline_s6_mode on)
else()
  set(baseline_s6_mode off)
endif()
add_test(NAME M7_M003_S6_M-003-S6-pnvy_defaultBuildNoSqlite
  COMMAND sh -c [=[
P=$1; B=$2; MODE=$3
CI="$P/.github/workflows/ci.yml"
[ -f "$CI" ] || { echo "FAIL no $CI"; exit 1; }
hits=$(grep -in -e sqlite -e GRAPHSTORE_BASELINES "$CI")
[ -z "$hits" ] || { echo "FAIL $CI names SQLite or GRAPHSTORE_BASELINES:"; printf '%s\n' "$hits" | sed 's/FAIL/F_AIL/g'; exit 1; }
if [ "$MODE" = off ]; then
  [ -f "$B/CMakeCache.txt" ] || { echo "FAIL no $B/CMakeCache.txt"; exit 1; }
  hits=$(grep -in sqlite "$B/CMakeCache.txt")
  [ -z "$hits" ] || { echo "FAIL default configure cache names SQLite:"; printf '%s\n' "$hits" | sed 's/FAIL/F_AIL/g'; exit 1; }
fi
echo "M-003-S6-pnvy PASS"
]=] sh ${PROJECT_SOURCE_DIR} ${CMAKE_BINARY_DIR} ${baseline_s6_mode}
)
set_tests_properties(M7_M003_S6_M-003-S6-pnvy_defaultBuildNoSqlite PROPERTIES
  PASS_REGULAR_EXPRESSION "M-003-S6-pnvy PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

if(NOT GRAPHSTORE_BASELINES)
  return()
endif()

set(baseline_scripts ${PROJECT_SOURCE_DIR}/tools)

function(graphstore_baseline_test name id script)
  add_test(NAME ${name}
    COMMAND sh -c "${graphstore_baseline_prelude}${script}" sh
      ${CMAKE_BINARY_DIR}
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${baseline_scripts}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 300
    PASS_REGULAR_EXPRESSION "${id} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()

# Shared shell helpers, prepended to every smoke script. masked prints files
# with FAIL rewritten; v prints the value of key $1 in the line $2;
# one_line sets line to the single line of $out matching the ERE $1 and lno
# to its number; run_engine runs graphstore_baseline for engine $1 in a fresh
# dir $D/$1 with the remaining arguments and sets out to its stdout file;
# run_warm runs graphstore_warm_lookup in a fresh dir $D/wl with the given
# arguments and sets wout to its stdout file.
set(graphstore_baseline_prelude [=[
B=$1; D=$2; S=$3
BL="$B/tools/baseline/graphstore_baseline"
WL="$B/tools/bench/graphstore_warm_lookup"
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
masked() { sed 's/FAIL/F_AIL/g' "$@"; }
v() { printf '%s\n' "$2" | tr ' ' '\n' | sed -n "s/^$1=//p"; }
one_line() {
  [ "$(grep -cE -- "$1" "$out")" -eq 1 ] || { echo "FAIL want one line matching '$1' in $out, got $(grep -cE -- "$1" "$out")"; exit 1; }
  line=$(grep -E -- "$1" "$out")
  lno=$(grep -nE -- "$1" "$out" | cut -d: -f1)
}
run_engine() {
  e=$1; shift
  mkdir -p -- "$D/$e" || { echo "FAIL mkdir $D/$e"; exit 1; }
  out="$D/$e.out"
  "$BL" "$D/$e" --engine "$e" "$@" > "$out" 2> "$D/$e.err"
  rc=$?
  cat "$out" "$D/$e.err"
  [ "$rc" -eq 0 ] || { echo "FAIL graphstore_baseline --engine $e $* exit $rc"; exit 1; }
}
run_warm() {
  mkdir -p -- "$D/wl" || { echo "FAIL mkdir $D/wl"; exit 1; }
  wout="$D/wl.out"
  "$WL" "$D/wl" "$@" > "$wout" 2> "$D/wl.err"
  rc=$?
  cat "$wout" "$D/wl.err"
  [ "$rc" -eq 0 ] || { echo "FAIL graphstore_warm_lookup $* exit $rc"; exit 1; }
}
warm_hash() {
  h=$(grep -E "^warm engine=graphstore kind=$1 " "$wout")
  [ "$(printf '%s\n' "$h" | grep -c .)" -eq 1 ] || { echo "FAIL graphstore_warm_lookup kind=$1 warm lines: '$h'"; exit 1; }
  v hash "$h"
}
]=])

# M-003-S1-pnvy: M7_M003_S1 with GRAPHSTORE_BASELINES=ON at 300 users 900
# friendships 50 lookups seed 7 graphstore_baseline --engine map and --engine
# sqlite print warm lines whose per-kind hashes equal graphstore_warm_lookup
# hashes at the same args.
graphstore_baseline_test(M7_M003_S1_M-003-S1-pnvy_baselineHashesMatchWarmLookup M-003-S1-pnvy [=[
run_warm --users 300 --friendships 900 --lookups 50 --seed 7
for e in map sqlite; do
  run_engine "$e" --users 300 --friendships 900 --lookups 50 --seed 7
  one_line "^loaded engine=$e users=300 friendships=900 friend_records=1800$"
  loaded_no=$lno
  one_line "^load engine=$e load_us=[0-9]+$"
  [ "$lno" -gt "$loaded_no" ] || { echo "FAIL $e load line is not after the loaded line"; exit 1; }
  prev=$lno
  if [ "$e" = map ]; then
    [ "$(grep -c '^open ' "$out")" -eq 0 ] || { echo "FAIL map prints an open line"; exit 1; }
    [ "$(grep -c '^pools ' "$out")" -eq 0 ] || { echo "FAIL map prints a pools line"; exit 1; }
  else
    one_line '^open engine=sqlite open_us=[0-9]+$'
    [ "$lno" -gt "$prev" ] || { echo "FAIL sqlite open line is not after the load line"; exit 1; }
    prev=$lno
    one_line '^pools engine=sqlite db_bytes=[0-9]+ cache_kib=[0-9]+$'
    [ "$lno" -gt "$prev" ] || { echo "FAIL sqlite pools line is not after the open line"; exit 1; }
    prev=$lno
    db=$(v db_bytes "$line"); ck=$(v cache_kib "$line")
    [ "$db" -gt 0 ] || { echo "FAIL sqlite db_bytes is 0: $line"; exit 1; }
    [ "$ck" -eq $(( (db + 1023) / 1024 + 1024 )) ] || { echo "FAIL sqlite cache_kib is not (db_bytes + 1023) / 1024 + 1024: $line"; exit 1; }
  fi
  [ "$(grep -c '^warm ' "$out")" -eq 3 ] || { echo "FAIL $e warm lines: $(grep -c '^warm ' "$out"), want 3"; exit 1; }
  [ "$(grep -c '^batch ' "$out")" -eq 3 ] || { echo "FAIL $e batch lines: $(grep -c '^batch ' "$out"), want 3"; exit 1; }
  for k in findUser friendsOf isFriend; do
    one_line "^warm engine=$e kind=$k n=50 min_ns=[0-9]+ median_ns=[0-9]+ p99_ns=[0-9]+ max_ns=[0-9]+ total_ns=[0-9]+ hash=[0-9]+$"
    wline=$line
    [ "$lno" -gt "$prev" ] || { echo "FAIL $e warm kind=$k line at $lno is not after line $prev"; exit 1; }
    mn=$(v min_ns "$wline"); md=$(v median_ns "$wline"); p99=$(v p99_ns "$wline"); mx=$(v max_ns "$wline"); tot=$(v total_ns "$wline")
    [ "$mn" -le "$md" ] && [ "$md" -le "$p99" ] && [ "$p99" -le "$mx" ] && [ "$mx" -le "$tot" ] ||
      { echo "FAIL $e warm kind=$k not min<=median<=p99<=max<=total: $wline"; exit 1; }
    wno=$lno
    one_line "^batch engine=$e kind=$k n=50 total_ns=[0-9]+ mean_ns=[0-9]+$"
    [ "$lno" -gt "$wno" ] || { echo "FAIL $e batch kind=$k line is not after its warm line"; exit 1; }
    [ "$(v mean_ns "$line")" -eq $(( $(v total_ns "$line") / 50 )) ] || { echo "FAIL $e batch kind=$k mean_ns is not total_ns/50: $line"; exit 1; }
    prev=$lno
    gh=$(warm_hash "$k") || { echo "$gh"; exit 1; }
    [ -n "$gh" ] && [ "$(v hash "$wline")" = "$gh" ] ||
      { echo "FAIL $e warm kind=$k hash=$(v hash "$wline") is not graphstore_warm_lookup's hash=$gh"; exit 1; }
  done
done
echo "M-003-S1-pnvy PASS"
]=])

# M-003-S3-pnvy: M7_M003_S3 --users 2 --friendships 0 --lookups 1 gives equal
# per-kind hashes for map and sqlite and graphstore_warm_lookup with
# friendsOf empty: the friendsOf hash is the hash of one empty list,
# 12161962213042174405, the value M7_M001_S5 pins for graphstore.
graphstore_baseline_test(M7_M003_S3_M-003-S3-pnvy_boundarySizesHashesMatch M-003-S3-pnvy [=[
run_warm --users 2 --friendships 0 --lookups 1 --seed 7
for e in map sqlite; do
  run_engine "$e" --users 2 --friendships 0 --lookups 1 --seed 7
  one_line "^loaded engine=$e users=2 friendships=0 friend_records=0$"
  for k in findUser friendsOf isFriend; do
    one_line "^warm engine=$e kind=$k n=1 [^ ]+( [^ ]+)* hash=[0-9]+$"
    eh=$(v hash "$line")
    gh=$(warm_hash "$k") || { echo "$gh"; exit 1; }
    [ -n "$gh" ] && [ "$eh" = "$gh" ] ||
      { echo "FAIL $e warm kind=$k hash=$eh is not graphstore_warm_lookup's hash=$gh"; exit 1; }
  done
  one_line "^warm engine=$e kind=friendsOf n=1 "
  [ "$(v hash "$line")" = 12161962213042174405 ] ||
    { echo "FAIL $e warm friendsOf hash=$(v hash "$line"), want the empty-list hash 12161962213042174405"; exit 1; }
done
echo "M-003-S3-pnvy PASS"
]=])

# M-003-S4-pnvy: M7_M003_S4 an unknown --engine value or a missing or
# repeated flag makes graphstore_baseline exit 2 with its usage line and
# baseline_time.sh refuses a non-empty workdir with exit 2 naming the
# directory.
graphstore_baseline_test(M7_M003_S4_M-003-S4-pnvy_usageAndNonEmptyWorkdirRefused M-003-S4-pnvy [=[
# label, then the graphstore_baseline arguments after the dir
refused() {
  label=$1; shift
  rm -rf -- "$D/r" && mkdir -p -- "$D/r" || { echo "FAIL mkdir"; exit 1; }
  "$BL" "$D/r" "$@" > "$D/r.out" 2> "$D/r.err"
  rc=$?
  masked "$D/r.out" "$D/r.err"
  [ "$rc" -eq 2 ] || { echo "FAIL graphstore_baseline with $label exit $rc, want 2"; exit 1; }
  grep -q '^usage: graphstore_baseline' "$D/r.err" || { echo "FAIL graphstore_baseline with $label stderr has no usage line"; exit 1; }
}
refused "--engine btree" --engine btree --users 300 --friendships 900 --lookups 50 --seed 7
refused "no --engine" --users 300 --friendships 900 --lookups 50 --seed 7
refused "no --seed" --engine map --users 300 --friendships 900 --lookups 50
refused "--users twice" --engine map --users 300 --users 300 --friendships 900 --lookups 50 --seed 7
refused "--engine twice" --engine map --engine sqlite --users 300 --friendships 900 --lookups 50 --seed 7
K="$D/k"
mkdir -p -- "$K" || { echo "FAIL setup"; exit 1; }
printf 'keep\n' > "$K/keep.txt"
sh "$S/baseline/baseline_time.sh" "$BL" "$K" map 300 900 50 7 > "$D/t.out" 2> "$D/t.err"
rc=$?
masked "$D/t.out" "$D/t.err"
[ "$rc" -eq 2 ] || { echo "FAIL baseline_time.sh with a non-empty workdir exit $rc, want 2"; exit 1; }
grep -qF -- "$K" "$D/t.err" || { echo "FAIL baseline_time.sh stderr has no line naming the workdir $K"; exit 1; }
[ "$(ls -A -- "$K")" = keep.txt ] && [ "$(cat "$K/keep.txt")" = keep ] ||
  { echo "FAIL baseline_time.sh changed the workdir $K"; exit 1; }
echo "M-003-S4-pnvy PASS"
]=])

# M-003-S5-pnvy: M7_M003_S5 a workdir whose parent is a regular file makes
# graphstore_baseline --engine sqlite exit 4 with a stderr line naming the
# database path and the SQLite error text. sqlite3_errmsg gives 'disk I/O
# error' for this path on macOS (open fails with ENOTDIR) and 'unable to open
# database file' where the OS maps it to SQLITE_CANTOPEN; either is accepted.
graphstore_baseline_test(M7_M003_S5_M-003-S5-pnvy_sqlitePathErrorNamed M-003-S5-pnvy [=[
printf 'not a dir\n' > "$D/f" || { echo "FAIL setup"; exit 1; }
W="$D/f/w"
"$BL" "$W" --engine sqlite --users 300 --friendships 900 --lookups 50 --seed 7 > "$D/r.out" 2> "$D/r.err"
rc=$?
masked "$D/r.out" "$D/r.err"
[ "$rc" -eq 4 ] || { echo "FAIL graphstore_baseline --engine sqlite under a regular file exit $rc, want 4"; exit 1; }
grep -F -- "$W/baseline.sqlite" "$D/r.err" | grep -qE 'disk I/O error|unable to open database file' ||
  { echo "FAIL stderr has no line naming $W/baseline.sqlite and the SQLite error text"; exit 1; }
echo "M-003-S5-pnvy PASS"
]=])
