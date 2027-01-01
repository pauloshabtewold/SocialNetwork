# Real-program smokes for the milestone 7 bench programs and scripts under
# tools/bench (M-001). Each shell test runs sh -c '<script>' sh B D S L
# [extra] with B the top build dir, D the test's own work dir under this
# build dir (removed and recreated first), S the repo tools dir and L the
# graphstore_lookup binary. The two new programs are found by the target file
# paths CMake gives for graphstore_warm_lookup and graphstore_open_time (the
# B/tools/bench layout m7_suite.sh reads); a tree without those targets gets
# paths that do not exist, so no stale binary is run. A passing
# script ends with a '<id> PASS' line; a failed check prints a line starting
# with FAIL. Output of a nested script that is expected to fail is printed
# through masked, so only this smoke's own checks print FAIL.

set(bench_m7_scripts ${PROJECT_SOURCE_DIR}/tools)

function(graphstore_bench_m7_test name id script)
  add_test(NAME ${name}
    COMMAND sh -c "${graphstore_bench_m7_prelude}${script}" sh
      ${CMAKE_BINARY_DIR}
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${bench_m7_scripts}
      $<TARGET_FILE:graphstore_lookup>
      ${ARGN}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 300
    PASS_REGULAR_EXPRESSION "${id} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()

foreach(prog warm_lookup open_time)
  if(TARGET graphstore_${prog})
    set(bench_m7_${prog} "$<TARGET_FILE:graphstore_${prog}>")
  else()
    set(bench_m7_${prog} "${CMAKE_CURRENT_BINARY_DIR}/missing-graphstore_${prog}")
  endif()
endforeach()

# Shared shell helpers, prepended to every smoke script. masked prints files
# with FAIL rewritten; v prints the value of key $1 in the line $2; line_no
# prints the number of the first line of $out equal to $1; before checks that
# line comes before line number $3; machine_before checks the uname, sysctl,
# sw_vers and info lines come before line $1 of $out; snap prints the entries
# and checksums of every file under a directory; one_line sets line to the
# single line of $out matching the ERE $1 and lno to its number.
set(graphstore_bench_m7_prelude "B=$1; D=$2; S=$3; L=$4
WL=\"${bench_m7_warm_lookup}\"
OT=\"${bench_m7_open_time}\"
")
string(APPEND graphstore_bench_m7_prelude [=[
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
masked() { sed 's/FAIL/F_AIL/g' "$@"; }
v() { printf '%s\n' "$2" | tr ' ' '\n' | sed -n "s/^$1=//p"; }
line_no() { grep -n -x -F -- "$1" "$out" | sed -n 1p | cut -d: -f1; }
before() {
  n=$(line_no "$1")
  [ -n "$n" ] || { echo "FAIL no line '$1' ($2)"; exit 1; }
  [ "$n" -lt "$3" ] || { echo "FAIL line '$1' ($2) at $n is not before line $3"; exit 1; }
}
machine_before() {
  before "$(uname -srm)" "uname -srm" "$1"
  if [ "$(uname -s)" = Darwin ]; then
    for key in hw.model machdep.cpu.brand_string hw.memsize hw.ncpu hw.perflevel0.physicalcpu hw.perflevel1.physicalcpu; do
      if val=$(sysctl -n "$key" 2> /dev/null) && [ -n "$val" ]; then
        before "$val" "$key" "$1"
      fi
    done
    before "$(sw_vers -productVersion)" "sw_vers -productVersion" "$1"
  fi
  for key in compiler build_type sanitizers ndebug; do
    n=$(grep -nE "^info $key=." "$out" | sed -n 1p | cut -d: -f1)
    [ -n "$n" ] || { echo "FAIL no info $key line"; exit 1; }
    [ "$n" -lt "$1" ] || { echo "FAIL info $key line is not before line $1"; exit 1; }
  done
}
snap() { (cd "$1" && ls -A -R && find . -type f | sort | while IFS= read -r f; do cksum "$f"; done); }
one_line() {
  [ "$(grep -cE -- "$1" "$out")" -eq 1 ] || { echo "FAIL want one line matching '$1', got $(grep -cE -- "$1" "$out")"; exit 1; }
  line=$(grep -E -- "$1" "$out")
  lno=$(grep -nE -- "$1" "$out" | cut -d: -f1)
}
M7_TINY="--prefix m7-smoke --users 300 --friendships 900 --lookups 50 --warm-lookups 50 --thread-lookups 300 --seed 7 --recovery-ops 20 --recovery-repeats 2 --open-repeats 2 --crc-bytes 65536 --small-users 60 --small-friendships 150 --queries 10 --slow-queries 3"
]=])

# M-001-S1-pnvy: M7_M001_S1 warm_lookup_time.sh at 300 users 900 friendships
# 50 lookups seed 7 prints the args, machine, info, loaded, load and pools
# lines, then per kind one warm line with data_reads=0 index_reads=0 and one
# batch line, then one timer line; each kind's warm hash equals the
# graphstore_lookup index-path hash at the same arguments.
graphstore_bench_m7_test(M7_M001_S1_M-001-S1-pnvy_warmLookupSmoke M-001-S1-pnvy [=[
out="$D/run.out"
sh "$S/bench/warm_lookup_time.sh" "$WL" "$D/w" 300 900 50 7 > "$out" 2> "$D/run.err"
rc=$?
cat "$out" "$D/run.err"
[ "$rc" -eq 0 ] || { echo "FAIL warm_lookup_time exit $rc"; exit 1; }
first=$(sed -n 1p "$out")
[ "$first" = "args $WL $D/w 300 900 50 7" ] || { echo "FAIL first line: $first"; exit 1; }
one_line '^loaded users=300 friendships=900 friend_records=1800 data_pages=[0-9]+ index_pages=[0-9]+ index_rebuilt=[01]$'
loaded_no=$lno
machine_before "$loaded_no"
one_line '^load load_us=[0-9]+ open_us=[0-9]+$'
[ "$lno" -gt "$loaded_no" ] || { echo "FAIL load line is not after the loaded line"; exit 1; }
one_line '^pools data_pages=[0-9]+ index_pages=[0-9]+ data_frames=[0-9]+ index_frames=[0-9]+$'
pools_no=$lno
[ "$pools_no" -gt "$loaded_no" ] || { echo "FAIL pools line is not after the loaded line"; exit 1; }
dp=$(v data_pages "$line"); ip=$(v index_pages "$line"); df=$(v data_frames "$line"); xf=$(v index_frames "$line")
[ "$df" -ge $((dp + 256)) ] && [ "$xf" -ge $((ip + 256)) ] ||
  { echo "FAIL pools frames are not at least the file pages plus 256: $line"; exit 1; }
[ "$(grep -c '^warm ' "$out")" -eq 3 ] || { echo "FAIL warm lines: $(grep -c '^warm ' "$out"), want 3"; exit 1; }
[ "$(grep -c '^batch ' "$out")" -eq 3 ] || { echo "FAIL batch lines: $(grep -c '^batch ' "$out"), want 3"; exit 1; }
mkdir -p -- "$D/lk" || { echo "FAIL mkdir"; exit 1; }
"$L" "$D/lk" --users 300 --friendships 900 --lookups 50 --seed 7 > "$D/lk.out" 2> "$D/lk.err"
rc=$?
cat "$D/lk.out" "$D/lk.err"
[ "$rc" -eq 0 ] || { echo "FAIL graphstore_lookup exit $rc"; exit 1; }
prev=$pools_no
for k in findUser friendsOf isFriend; do
  one_line "^warm engine=graphstore kind=$k n=50 min_ns=[0-9]+ median_ns=[0-9]+ p99_ns=[0-9]+ max_ns=[0-9]+ total_ns=[0-9]+ data_reads=0 index_reads=0 hash=[0-9]+$"
  wline=$line
  [ "$lno" -gt "$prev" ] || { echo "FAIL warm kind=$k line at $lno is not after line $prev"; exit 1; }
  mn=$(v min_ns "$wline"); md=$(v median_ns "$wline"); p99=$(v p99_ns "$wline"); mx=$(v max_ns "$wline"); tot=$(v total_ns "$wline")
  [ "$mn" -le "$md" ] && [ "$md" -le "$p99" ] && [ "$p99" -le "$mx" ] && [ "$mx" -le "$tot" ] ||
    { echo "FAIL warm kind=$k not min<=median<=p99<=max<=total: $wline"; exit 1; }
  wno=$lno
  one_line "^batch engine=graphstore kind=$k n=50 total_ns=[0-9]+ mean_ns=[0-9]+$"
  [ "$lno" -gt "$wno" ] || { echo "FAIL batch kind=$k line is not after its warm line"; exit 1; }
  [ "$(v mean_ns "$line")" -eq $(( $(v total_ns "$line") / 50 )) ] || { echo "FAIL batch kind=$k mean_ns is not total_ns/50: $line"; exit 1; }
  prev=$lno
  lk=$(grep -E "^lookup kind=$k path=index n=50 " "$D/lk.out")
  [ "$(printf '%s\n' "$lk" | grep -c .)" -eq 1 ] || { echo "FAIL graphstore_lookup kind=$k path=index lines: '$lk'"; exit 1; }
  [ -n "$(v hash "$lk")" ] && [ "$(v hash "$wline")" = "$(v hash "$lk")" ] ||
    { echo "FAIL warm kind=$k hash=$(v hash "$wline") is not graphstore_lookup's index hash=$(v hash "$lk")"; exit 1; }
done
one_line '^timer n=50 median_ns=[0-9]+ p99_ns=[0-9]+$'
[ "$lno" -gt "$prev" ] || { echo "FAIL timer line is not after the last batch line"; exit 1; }
[ "$(v median_ns "$line")" -le "$(v p99_ns "$line")" ] || { echo "FAIL timer median_ns above p99_ns: $line"; exit 1; }
echo "M-001-S1-pnvy PASS"
]=])

# M-001-S2-pnvy: M7_M001_S2 open_time.sh at 300 users 900 friendships seed 7
# 20 ops 2 repeats and 65536 crc bytes prints two open lines and one summary
# line for each of store-clean, network-clean, store-wal and network-wal, with
# records_scanned=20 on each store-wal line, and one crc32 line with
# bytes=65536.
graphstore_bench_m7_test(M7_M001_S2_M-001-S2-pnvy_openTimeSmoke M-001-S2-pnvy [=[
out="$D/run.out"
sh "$S/bench/open_time.sh" "$OT" "$D/w" 300 900 7 20 2 65536 > "$out" 2> "$D/run.err"
rc=$?
cat "$out" "$D/run.err"
[ "$rc" -eq 0 ] || { echo "FAIL open_time exit $rc"; exit 1; }
first=$(sed -n 1p "$out")
[ "$first" = "args $OT $D/w 300 900 7 20 2 65536" ] || { echo "FAIL first line: $first"; exit 1; }
open_first=$(grep -n '^open ' "$out" | sed -n 1p | cut -d: -f1)
[ -n "$open_first" ] || { echo "FAIL no open line"; exit 1; }
machine_before "$open_first"
[ "$(grep -c '^open ' "$out")" -eq 12 ] || { echo "FAIL open lines: $(grep -c '^open ' "$out"), want 12"; exit 1; }
prev=0
for k in store-clean network-clean store-wal network-wal; do
  case $k in
    store-wal) tail_re=' records_scanned=20 images_applied=[0-9]+ images_skipped=[0-9]+ index_images_applied=[0-9]+ index_rebuilt=[01]' ;;
    network-wal) tail_re=' records_scanned=[0-9]+ images_applied=[0-9]+ images_skipped=[0-9]+ index_images_applied=[0-9]+ index_rebuilt=[01]' ;;
    *) tail_re='' ;;
  esac
  [ "$(grep -c "^open kind=$k repeat=" "$out")" -eq 2 ] || { echo "FAIL open kind=$k repeat lines: $(grep -c "^open kind=$k repeat=" "$out"), want 2"; exit 1; }
  [ "$(grep -cE "^open kind=$k repeat=[0-9]+ open_us=[0-9]+$tail_re\$" "$out")" -eq 2 ] ||
    { echo "FAIL open kind=$k repeat lines do not match 'open kind=$k repeat=<r> open_us=<n>$tail_re'"; exit 1; }
  reps=$(grep "^open kind=$k repeat=" "$out" | sed -E 's/^open kind=[a-z-]+ repeat=([0-9]+) .*/\1/' | tr '\n' ' ')
  [ "$reps" = "1 2 " ] || [ "$reps" = "0 1 " ] || { echo "FAIL open kind=$k repeats '$reps', want two consecutive repeat numbers"; exit 1; }
  us=$(grep "^open kind=$k repeat=" "$out" | sed -E 's/^.* open_us=([0-9]+).*$/\1/' | sort -n | sed -n 1p)
  one_line "^open kind=$k summary median_us=[0-9]+$"
  [ "$(v median_us "$line")" = "$us" ] || { echo "FAIL open kind=$k summary median_us=$(v median_us "$line"), want the lower middle $us"; exit 1; }
  for r in $(grep -n "^open kind=$k repeat=" "$out" | cut -d: -f1); do
    [ "$r" -gt "$prev" ] && [ "$r" -lt "$lno" ] || { echo "FAIL open kind=$k repeat line $r is not between line $prev and its summary line $lno"; exit 1; }
  done
  prev=$lno
done
[ "$(grep -c '^crc32 ' "$out")" -eq 1 ] || { echo "FAIL crc32 lines: $(grep -c '^crc32 ' "$out"), want 1"; exit 1; }
one_line '^crc32 bytes=65536 repeats=2 min_ns=[0-9]+ median_ns=[0-9]+ max_ns=[0-9]+ bytes_per_sec=[0-9]+ value=[^ ]+$'
mn=$(v min_ns "$line"); md=$(v median_ns "$line"); mx=$(v max_ns "$line"); bps=$(v bytes_per_sec "$line")
[ "$mn" -le "$md" ] && [ "$md" -le "$mx" ] || { echo "FAIL crc32 not min<=median<=max: $line"; exit 1; }
if [ "$md" -eq 0 ]; then want=0; else want=$((65536 * 1000000000 / md)); fi
[ "$bps" -eq "$want" ] || { echo "FAIL crc32 bytes_per_sec=$bps, want 65536*1000000000/median_ns = $want"; exit 1; }
echo "M-001-S2-pnvy PASS"
]=])

# M-001-S3-pnvy: M7_M001_S3 m7_suite.sh at the tiny sizes with --prefix
# m7-smoke writes m7-smoke-suite.txt holding the args line then nine
# 'step <name> exit=0' lines in suite order, and one m7-smoke-<step>.txt per
# step whose first line is that step's args line.
graphstore_bench_m7_test(M7_M001_S3_M-001-S3-pnvy_suiteTiny M-001-S3-pnvy [=[
O="$D/o"
sh "$S/bench/m7_suite.sh" "$B" "$D/w" "$O" $M7_TINY > "$D/run.out" 2> "$D/run.err"
rc=$?
cat "$D/run.out" "$D/run.err"
for f in "$O"/m7-smoke-*.txt; do [ -f "$f" ] && { echo "--- $f"; cat "$f"; }; done
[ "$rc" -eq 0 ] || { echo "FAIL m7_suite exit $rc"; exit 1; }
want="args $B $D/w $O $M7_TINY
step load exit=0
step lookup-time exit=0
step read-threads exit=0
step recovery-time exit=0
step recovery-large exit=0
step graph-large exit=0
step graph-small exit=0
step warm-lookup exit=0
step open-time exit=0"
[ -f "$O/m7-smoke-suite.txt" ] || { echo "FAIL no $O/m7-smoke-suite.txt"; exit 1; }
[ "$(cat "$O/m7-smoke-suite.txt")" = "$want" ] || { echo "FAIL m7-smoke-suite.txt does not hold the args line and nine step exit=0 lines in order"; exit 1; }
n=$(ls -1 "$O" | grep -c '^m7-smoke-.*\.txt$')
[ "$n" -eq 10 ] || { echo "FAIL $O holds $n m7-smoke-*.txt files, want 10"; exit 1; }
# step file, program, trailing args of its args line, a line it must hold
check_step() {
  [ -f "$O/$1" ] || { echo "FAIL no $O/$1"; exit 1; }
  first=$(sed -n 1p "$O/$1")
  case $first in
    "args $2 "*" $3") ;;
    *) echo "FAIL $1 first line '$first', want 'args $2 <workdir> $3'"; exit 1 ;;
  esac
  grep -qE "$4" "$O/$1" || { echo "FAIL $1 lacks a line matching '$4'"; exit 1; }
}
check_step m7-smoke-load.txt "$B/tools/cli/graphstore" "300 900 7" '^verify index=ok$'
check_step m7-smoke-lookup-time.txt "$B/tools/lookup/graphstore_lookup" "300 900 50 7" '^agree kind=isFriend equal=1$'
check_step m7-smoke-read-threads.txt "$B/tools/lookup/graphstore_read_threads" "300 900 300 7" '^read threads=8 lookups=300 '
check_step m7-smoke-recovery-time.txt "$B/tools/crash/graphstore_crash" "20 2" '^repeat 2 '
check_step m7-smoke-recovery-large.txt "$B/tools/cli/graphstore" "300 900 7 20" '^recovery confirmed=20 users=310 expected_users=310 friend_records=1820 expected_friend_records=1820 index=ok$'
check_step m7-smoke-graph-large.txt "$B/tools/bench/graphstore_graph_bench" "300 900 10 0 7" '^query kind=groups n=10 '
check_step m7-smoke-graph-small.txt "$B/tools/bench/graphstore_graph_bench" "60 150 10 3 7" '^query kind=distance n=3 '
check_step m7-smoke-warm-lookup.txt "$B/tools/bench/graphstore_warm_lookup" "300 900 50 7" '^warm engine=graphstore kind=isFriend n=50 .* data_reads=0 index_reads=0 hash=[0-9]+$'
check_step m7-smoke-open-time.txt "$B/tools/bench/graphstore_open_time" "300 900 7 20 2 65536" '^crc32 bytes=65536 repeats=2 '
grep -qE '^open kind=store-wal repeat=[0-9]+ open_us=[0-9]+ records_scanned=20 ' "$O/m7-smoke-open-time.txt" ||
  { echo "FAIL m7-smoke-open-time.txt lacks a store-wal line with records_scanned=20"; exit 1; }
echo "M-001-S3-pnvy PASS"
]=])
set_tests_properties(M7_M001_S3_M-001-S3-pnvy_suiteTiny PROPERTIES RUN_SERIAL TRUE)

# M-001-S4-pnvy: M7_M001_S4 the committed docs/measurements/m7-before-*.txt
# files are the ten raw files of the documented before run: the suite file's
# args line and nine step exit=0 lines, each step file's args line, Release
# info lines, three agree lines with equal=1 and three graphstore warm lines
# with data_reads=0 index_reads=0.
add_test(NAME M7_M001_S4_M-001-S4-pnvy_beforeRawFiles
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/before_raw_test.cmake
)
set_tests_properties(M7_M001_S4_M-001-S4-pnvy_beforeRawFiles PROPERTIES
  PASS_REGULAR_EXPRESSION "M7_M001_S4 PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# M-001-S5-pnvy: M7_M001_S5 graphstore_warm_lookup with --users 2
# --friendships 0 --lookups 1 and graphstore_open_time with --users 2
# --friendships 0 --ops 1 exit 0; the warm friendsOf hash is the hash of one
# empty list, 12161962213042174405, the value graphstore_lookup prints for
# friendsOf at these sizes.
graphstore_bench_m7_test(M7_M001_S5_M-001-S5-pnvy_boundarySizes M-001-S5-pnvy [=[
out="$D/warm.out"
mkdir -p -- "$D/a" "$D/b" || { echo "FAIL mkdir"; exit 1; }
"$WL" "$D/a" --users 2 --friendships 0 --lookups 1 --seed 7 > "$out" 2> "$D/warm.err"
rc=$?
cat "$out" "$D/warm.err"
[ "$rc" -eq 0 ] || { echo "FAIL graphstore_warm_lookup at 2 users 0 friendships exit $rc"; exit 1; }
one_line '^loaded users=2 friendships=0 friend_records=0 '
for k in findUser friendsOf isFriend; do
  one_line "^warm engine=graphstore kind=$k n=1 [^ ]+( [^ ]+)* hash=[0-9]+$"
done
one_line '^warm engine=graphstore kind=friendsOf n=1 '
[ "$(v hash "$line")" = 12161962213042174405 ] || { echo "FAIL warm friendsOf hash=$(v hash "$line"), want the empty-list hash 12161962213042174405"; exit 1; }
out="$D/open.out"
"$OT" "$D/b" --users 2 --friendships 0 --seed 7 --ops 1 --repeats 1 --crc-bytes 1 > "$out" 2> "$D/open.err"
rc=$?
cat "$out" "$D/open.err"
[ "$rc" -eq 0 ] || { echo "FAIL graphstore_open_time at 2 users 0 friendships 1 op exit $rc"; exit 1; }
for k in store-clean network-clean store-wal network-wal; do
  [ "$(grep -cE "^open kind=$k repeat=[0-9]+ open_us=[0-9]+( |$)" "$out")" -eq 1 ] || { echo "FAIL open kind=$k repeat lines, want 1"; exit 1; }
  one_line "^open kind=$k summary median_us=[0-9]+$"
done
one_line '^crc32 bytes=1 repeats=1 '
echo "M-001-S5-pnvy PASS"
]=])

# M-001-S6-pnvy: M7_M001_S6 m7_suite.sh refuses a --prefix outside
# ^m7-[a-z]+$, a repeated or missing flag, and a zero --warm-lookups,
# --open-repeats or --crc-bytes (or --crc-bytes above 1073741824) with exit 2
# and a usage line on stderr, and creates neither the workdir nor the outdir.
graphstore_bench_m7_test(M7_M001_S6_M-001-S6-pnvy_badArgsRefused M-001-S6-pnvy [=[
X="$D/x"; O="$D/xo"
U="$S/bench/m7_suite.sh"
# label, then the m7_suite.sh flags
refused() {
  label=$1; shift
  sh "$U" "$B" "$X" "$O" "$@" > "$D/r.out" 2> "$D/r.err"
  rc=$?
  cat "$D/r.out" "$D/r.err"
  [ "$rc" -eq 2 ] || { echo "FAIL $label exit $rc, want 2"; exit 1; }
  grep -q 'usage' "$D/r.err" || { echo "FAIL $label stderr has no usage line"; exit 1; }
  [ ! -e "$X" ] || { echo "FAIL $label created $X"; exit 1; }
  [ ! -e "$O" ] || { echo "FAIL $label created $O"; exit 1; }
}
A="--users 10 --friendships 5 --lookups 5"
Z="--thread-lookups 5 --seed 7 --recovery-ops 3 --recovery-repeats 1"
Y="--small-users 6 --small-friendships 4 --queries 5 --slow-queries 2"
for p in m6-smoke m7- m7-Smoke m7-smoke1 m7-smoke-x m7_smoke xm7-smoke "m7-a/b" ""; do
  refused "prefix '$p'" --prefix "$p" $A --warm-lookups 5 $Z --open-repeats 1 --crc-bytes 64 $Y
done
refused "missing --prefix" $A --warm-lookups 5 $Z --open-repeats 1 --crc-bytes 64 $Y
refused "missing --crc-bytes" --prefix m7-x $A --warm-lookups 5 $Z --open-repeats 1 $Y
refused "missing --warm-lookups" --prefix m7-x $A $Z --open-repeats 1 --crc-bytes 64 $Y
refused "repeated --seed in place of --slow-queries" --prefix m7-x $A --warm-lookups 5 $Z --open-repeats 1 --crc-bytes 64 --small-users 6 --small-friendships 4 --queries 5 --seed 7
refused "repeated --prefix" --prefix m7-x $A --warm-lookups 5 $Z --open-repeats 1 --crc-bytes 64 $Y --prefix m7-x
refused "--warm-lookups 0" --prefix m7-x $A --warm-lookups 0 $Z --open-repeats 1 --crc-bytes 64 $Y
refused "--open-repeats 0" --prefix m7-x $A --warm-lookups 5 $Z --open-repeats 0 --crc-bytes 64 $Y
refused "--crc-bytes 0" --prefix m7-x $A --warm-lookups 5 $Z --open-repeats 1 --crc-bytes 0 $Y
refused "--crc-bytes 1073741825" --prefix m7-x $A --warm-lookups 5 $Z --open-repeats 1 --crc-bytes 1073741825 $Y
echo "M-001-S6-pnvy PASS"
]=])

# M-001-S7-pnvy: M7_M001_S7 m7_suite.sh, warm_lookup_time.sh and open_time.sh
# refuse a workdir or outdir that holds a file with exit 2 and a stderr line
# naming that directory, and leave its entries and bytes unchanged.
graphstore_bench_m7_test(M7_M001_S7_M-001-S7-pnvy_nonEmptyDirsRefused M-001-S7-pnvy [=[
K="$D/k"
mkdir -p -- "$K/sub" || { echo "FAIL setup"; exit 1; }
printf 'keep\n' > "$K/keep.txt"
printf 'inner bytes\n' > "$K/sub/inner.bin"
before_snap=$(snap "$K")
# script, kind, then the script arguments
refused() {
  me=$1; kind=$2; shift 2
  sh "$S/bench/$me" "$@" > "$D/r.out" 2> "$D/r.err"
  rc=$?
  cat "$D/r.out" "$D/r.err"
  [ "$rc" -eq 2 ] || { echo "FAIL $me with a non-empty $kind exit $rc, want 2"; exit 1; }
  grep -qF -- "$K" "$D/r.err" || { echo "FAIL $me stderr has no line naming the $kind $K"; exit 1; }
  [ "$(snap "$K")" = "$before_snap" ] || { echo "FAIL $me changed the entries or bytes of $K"; exit 1; }
}
refused warm_lookup_time.sh workdir "$WL" "$K" 300 900 50 7
refused open_time.sh workdir "$OT" "$K" 300 900 7 20 2 65536
refused m7_suite.sh workdir "$B" "$K" "$D/o1" $M7_TINY
mkdir -p -- "$D/e" || { echo "FAIL setup"; exit 1; }
refused m7_suite.sh outdir "$B" "$D/e" "$K" $M7_TINY
echo "M-001-S7-pnvy PASS"
]=])

# M-001-S8-pnvy: M7_M001_S8 m7_suite.sh with a build dir holding every binary
# but graphstore_warm_lookup exits 1 after step warm-lookup: the suite file
# ends with 'step warm-lookup exit=<nonzero>', stderr names the step and
# open-time never runs.
graphstore_bench_m7_test(M7_M001_S8_M-001-S8-pnvy_failedStepNamed M-001-S8-pnvy [=[
C="$D/b"; O="$D/o"
mkdir -p -- "$C/tools/cli" "$C/tools/lookup" "$C/tools/crash" "$C/tools/bench" || { echo "FAIL setup"; exit 1; }
cp "$B/tools/cli/graphstore" "$C/tools/cli/" &&
  cp "$B/tools/lookup/graphstore_lookup" "$B/tools/lookup/graphstore_read_threads" "$C/tools/lookup/" &&
  cp "$B/tools/crash/graphstore_crash" "$C/tools/crash/" &&
  cp "$B/tools/bench/graphstore_graph_bench" "$C/tools/bench/" || { echo "FAIL copying the binaries"; exit 1; }
args="--prefix m7-fail --users 60 --friendships 150 --lookups 20 --warm-lookups 20 --thread-lookups 40 --seed 3 --recovery-ops 5 --recovery-repeats 1 --open-repeats 1 --crc-bytes 4096 --small-users 20 --small-friendships 30 --queries 5 --slow-queries 2"
sh "$S/bench/m7_suite.sh" "$C" "$D/w" "$O" $args > "$D/run.out" 2> "$D/run.err"
rc=$?
masked "$D/run.out" "$D/run.err"
for f in "$O"/m7-fail-*.txt; do [ -f "$f" ] && { echo "--- $f"; masked "$f"; }; done
[ "$rc" -eq 1 ] || { echo "FAIL m7_suite with no graphstore_warm_lookup exit $rc, want 1"; exit 1; }
[ -f "$O/m7-fail-suite.txt" ] || { echo "FAIL no $O/m7-fail-suite.txt"; exit 1; }
[ "$(sed -n 1p "$O/m7-fail-suite.txt")" = "args $C $D/w $O $args" ] || { echo "FAIL m7-fail-suite.txt args line"; exit 1; }
want="step load exit=0
step lookup-time exit=0
step read-threads exit=0
step recovery-time exit=0
step recovery-large exit=0
step graph-large exit=0
step graph-small exit=0"
[ "$(sed -n '2,8p' "$O/m7-fail-suite.txt")" = "$want" ] || { echo "FAIL m7-fail-suite.txt lacks the seven passing steps before warm-lookup"; exit 1; }
last=$(sed -n 9p "$O/m7-fail-suite.txt")
code=$(printf '%s\n' "$last" | sed -n 's/^step warm-lookup exit=\([0-9]*\)$/\1/p')
[ -n "$code" ] && [ "$code" -ne 0 ] || { echo "FAIL m7-fail-suite.txt line 9 '$last', want 'step warm-lookup exit=<nonzero>'"; exit 1; }
[ "$(grep -c . "$O/m7-fail-suite.txt")" -eq 9 ] || { echo "FAIL m7-fail-suite.txt holds a line after the failed step"; exit 1; }
grep -q 'warm-lookup' "$D/run.err" || { echo "FAIL stderr has no line naming step warm-lookup"; exit 1; }
[ ! -e "$O/m7-fail-open-time.txt" ] || { echo "FAIL m7_suite ran open-time after warm-lookup failed"; exit 1; }
[ ! -e "$D/w/open-time" ] || { echo "FAIL m7_suite made an open-time workdir after warm-lookup failed"; exit 1; }
echo "M-001-S8-pnvy PASS"
]=])

# M-001-S9-pnvy (keep): tools/lookup and tools/crash match
# tests/bench_tools/locked_tools.cksum, tools/bench/bench_suite.sh keeps its
# checksum 2233617386 5710, and M_002_S9_sxcl_lockedToolSmokesPass with every
# other tests/bench_tools smoke passes in a nested ctest, 9 of 9. RUN_SERIAL
# keeps the nested smokes from sharing work dirs with a parallel run of the
# same tests.
graphstore_bench_m7_test(M7_M001_S9_M-001-S9-pnvy_lockedToolsKept M-001-S9-pnvy [=[
CT=$5; LOCK=$6
got=$(cd "$S" && for f in lookup/* crash/*; do [ -f "$f" ] && printf '%s %s\n' "$f" "$(cksum < "$f")"; done)
[ "$got" = "$(cat "$LOCK")" ] || { echo "FAIL tools/lookup or tools/crash differ from locked_tools.cksum"; printf '%s\n' "$got"; exit 1; }
[ "$(cksum < "$S/bench/bench_suite.sh")" = "2233617386 5710" ] || { echo "FAIL tools/bench/bench_suite.sh checksum $(cksum < "$S/bench/bench_suite.sh"), want 2233617386 5710"; exit 1; }
"$CT" --test-dir "$B" -R '^M_002_S[1-9]_sxcl_' --no-tests=error --output-on-failure > "$D/nested.txt" 2>&1
rc=$?
masked "$D/nested.txt"
[ "$rc" -eq 0 ] || { echo "FAIL bench_tools smokes exit $rc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 9$' "$D/nested.txt" || { echo "FAIL not 9 of 9 bench_tools smokes passed"; exit 1; }
echo "M-001-S9-pnvy PASS"
]=] ${CMAKE_CTEST_COMMAND} ${PROJECT_SOURCE_DIR}/tests/bench_tools/locked_tools.cksum)
set_tests_properties(M7_M001_S9_M-001-S9-pnvy_lockedToolsKept PROPERTIES
  TIMEOUT 1800
  RUN_SERIAL TRUE)
