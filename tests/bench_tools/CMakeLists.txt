# Real-program smokes for the milestone 6 bench scripts under tools/bench.
# Each test runs sh -c '<script>' sh G GB D S B [extra] with G the graphstore
# binary, GB the graphstore_graph_bench binary, D the test's own work dir
# under this build dir (removed and recreated first), S the repo tools dir
# and B the top build dir. A passing script ends with a '<id> PASS' line; a
# failed check prints a line starting with FAIL. Output of a nested script
# that is expected to hold a FAIL line is printed through masked, so only
# this smoke's own checks print FAIL.

set(bench_tools_scripts ${PROJECT_SOURCE_DIR}/tools)

function(graphstore_bench_tools_test name id script)
  add_test(NAME ${name}
    COMMAND sh -c "${graphstore_bench_prelude}${script}" sh
      $<TARGET_FILE:graphstore>
      $<TARGET_FILE:graphstore_graph_bench>
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${bench_tools_scripts}
      ${CMAKE_BINARY_DIR}
      ${ARGN}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 300
    PASS_REGULAR_EXPRESSION "${id} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()

# Shared shell helpers, prepended to every smoke script. masked prints files
# with FAIL rewritten; mask prints a file with every timing value replaced by
# T; v prints the value of key $1 in the line $2; before checks that the
# first line equal to $1 comes before line number $3 of $out; snap prints the
# entries and checksums of every file under a directory.
set(graphstore_bench_prelude [=[
G=$1; GB=$2; D=$3; S=$4; B=$5
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
masked() { sed 's/FAIL/F_AIL/g' "$@"; }
mask() { sed -E 's/(read_us|store_us|open_us|lookup_ns)=[0-9]+/\1=T/g' "$1"; }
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
  else
    before "$(nproc)" "nproc" "$1"
  fi
  for key in compiler build_type sanitizers ndebug; do
    n=$(grep -nE "^info $key=." "$out" | sed -n 1p | cut -d: -f1)
    [ -n "$n" ] || { echo "FAIL no info $key line"; exit 1; }
    [ "$n" -lt "$1" ] || { echo "FAIL info $key line is not before line $1"; exit 1; }
  done
}
snap() { (cd "$1" && ls -A -R && find . -type f | sort | while IFS= read -r f; do cksum "$f"; done); }
SUITE_TINY="--users 300 --friendships 900 --lookups 50 --thread-lookups 300 --seed 7 --recovery-ops 20 --recovery-repeats 2 --small-users 60 --small-friendships 150 --queries 10 --slow-queries 3"
# Checks the graph_time.sh output in $out: one query line of kind $1 with
# n=$2, min<=median<=p99<=max<=total, after line $3; sets qline.
query_line() {
  qline=$(grep -E "^query kind=$1 n=$2 min_ns=[0-9]+ median_ns=[0-9]+ p99_ns=[0-9]+ max_ns=[0-9]+ total_ns=[0-9]+ hash=[0-9]+$" "$out")
  [ "$(printf '%s\n' "$qline" | grep -c .)" -eq 1 ] || { echo "FAIL query kind=$1 n=$2 lines: '$qline'"; exit 1; }
  [ "$(grep -c "^query kind=$1 " "$out")" -eq 1 ] || { echo "FAIL more than one query kind=$1 line"; exit 1; }
  mn=$(v min_ns "$qline"); md=$(v median_ns "$qline"); p99=$(v p99_ns "$qline"); mx=$(v max_ns "$qline"); tot=$(v total_ns "$qline")
  [ "$mn" -le "$md" ] && [ "$md" -le "$p99" ] && [ "$p99" -le "$mx" ] && [ "$mx" -le "$tot" ] ||
    { echo "FAIL kind=$1 not min<=median<=p99<=max<=total: $qline"; exit 1; }
  qn=$(grep -n "^query kind=$1 " "$out" | cut -d: -f1)
  [ "$qn" -gt "$3" ] || { echo "FAIL query kind=$1 line at $qn is not after line $3"; exit 1; }
}
# Checks the loaded and open lines of graph_time.sh output in $out for $1
# users, $2 friendships; sets loaded_no and open_no.
loaded_open() {
  [ "$(grep -c '^loaded ' "$out")" -eq 1 ] || { echo "FAIL loaded lines: $(grep -c '^loaded ' "$out"), want 1"; exit 1; }
  grep -qE "^loaded users=$1 friendships=$2 friend_records=$(($2 * 2))( [a-z_]+=[^ ]+)*$" "$out" ||
    { echo "FAIL loaded line: $(grep '^loaded ' "$out"), want users=$1 friendships=$2 friend_records=$(($2 * 2))"; exit 1; }
  loaded_no=$(grep -n '^loaded ' "$out" | cut -d: -f1)
  [ "$(grep -c '^open ' "$out")" -eq 1 ] || { echo "FAIL open lines: $(grep -c '^open ' "$out"), want 1"; exit 1; }
  grep -qE '^open open_us=[0-9]+( [a-z_]+=[^ ]+)*$' "$out" || { echo "FAIL open line: $(grep '^open ' "$out")"; exit 1; }
  open_no=$(grep -n '^open ' "$out" | cut -d: -f1)
  [ "$open_no" -gt "$loaded_no" ] || { echo "FAIL open line is not after the loaded line"; exit 1; }
}
]=])

# M-002-S1-nqlr: graph_time.sh with 300 users 900 friendships 20 queries 5
# slow queries seed 7 prints the args line, the machine and info lines before
# the loaded line, then one query line per kind path groups suggest distance
# with min_ns<=median_ns<=p99_ns<=max_ns, and exits 0.
graphstore_bench_tools_test(M_002_S1_sxcl_graphTimeSmoke M-002-S1-nqlr [=[
out="$D/run.out"
sh "$S/bench/graph_time.sh" "$GB" "$D/w" 300 900 20 5 7 > "$out" 2> "$D/run.err"
rc=$?
cat "$out" "$D/run.err"
[ "$rc" -eq 0 ] || { echo "FAIL graph_time exit $rc"; exit 1; }
first=$(sed -n 1p "$out")
[ "$first" = "args $GB $D/w 300 900 20 5 7" ] || { echo "FAIL first line: $first"; exit 1; }
loaded_open 300 900
machine_before "$loaded_no"
query_line path 20 "$open_no"
query_line groups 20 "$open_no"
query_line suggest 5 "$open_no"
query_line distance 5 "$open_no"
[ "$(grep -c '^query ' "$out")" -eq 4 ] || { echo "FAIL query lines: $(grep -c '^query ' "$out"), want 4"; exit 1; }
echo "M-002-S1-nqlr PASS"
]=])

# M-002-S2-nqlr: bench_suite.sh at tiny sizes writes the seven step files and
# m6-suite.txt into the outdir; each step file starts with its args line and
# holds its script's output; m6-suite.txt holds the args line and one
# 'step <name> exit=0' line per step in order; the suite exits 0.
graphstore_bench_tools_test(M_002_S2_sxcl_benchSuiteTiny M-002-S2-nqlr [=[
O="$D/o"
sh "$S/bench/bench_suite.sh" "$B" "$D/w" "$O" $SUITE_TINY > "$D/run.out" 2> "$D/run.err"
rc=$?
cat "$D/run.out" "$D/run.err"
for f in "$O"/m6-*.txt; do [ -f "$f" ] && { echo "--- $f"; cat "$f"; }; done
[ "$rc" -eq 0 ] || { echo "FAIL bench_suite exit $rc"; exit 1; }
want="args $B $D/w $O $SUITE_TINY
step load exit=0
step lookup-time exit=0
step read-threads exit=0
step recovery-time exit=0
step recovery-large exit=0
step graph-large exit=0
step graph-small exit=0"
[ "$(cat "$O/m6-suite.txt")" = "$want" ] || { echo "FAIL m6-suite.txt does not hold the args line and seven step exit=0 lines"; exit 1; }
# step file, program, trailing args of its args line
check_step() {
  [ -f "$O/$1" ] || { echo "FAIL no $O/$1"; exit 1; }
  first=$(sed -n 1p "$O/$1")
  case $first in
    "args $2 "*" $3") ;;
    *) echo "FAIL $1 first line '$first', want 'args $2 <workdir> $3'"; exit 1 ;;
  esac
  grep -qE "$4" "$O/$1" || { echo "FAIL $1 lacks a line matching '$4'"; exit 1; }
}
check_step m6-load.txt "$B/tools/cli/graphstore" "300 900 7" '^verify index=ok$'
grep -qE '^load file=.* users=300 friendships=900 friend_records=1800 ' "$O/m6-load.txt" || { echo "FAIL m6-load.txt load line"; exit 1; }
check_step m6-lookup-time.txt "$B/tools/lookup/graphstore_lookup" "300 900 50 7" '^lookup kind='
check_step m6-read-threads.txt "$B/tools/lookup/graphstore_read_threads" "300 900 300 7" '^read threads=8 lookups=300 '
check_step m6-recovery-time.txt "$B/tools/crash/graphstore_crash" "20 2" '^repeat 2 '
check_step m6-recovery-large.txt "$B/tools/cli/graphstore" "300 900 7 20" '^recovery confirmed=20 users=310 expected_users=310 friend_records=1820 expected_friend_records=1820 index=ok$'
check_step m6-graph-large.txt "$B/tools/bench/graphstore_graph_bench" "300 900 10 0 7" '^query kind=groups n=10 '
grep -qE '^query kind=(suggest|distance) ' "$O/m6-graph-large.txt" && { echo "FAIL m6-graph-large.txt holds a suggest or distance line"; exit 1; }
grep -qE '^loaded users=300 friendships=900 friend_records=1800( |$)' "$O/m6-graph-large.txt" || { echo "FAIL m6-graph-large.txt loaded line"; exit 1; }
check_step m6-graph-small.txt "$B/tools/bench/graphstore_graph_bench" "60 150 10 3 7" '^query kind=distance n=3 '
grep -qE '^loaded users=60 friendships=150 friend_records=300( |$)' "$O/m6-graph-small.txt" || { echo "FAIL m6-graph-small.txt loaded line"; exit 1; }
echo "M-002-S2-nqlr PASS"
]=])
set_tests_properties(M_002_S2_sxcl_benchSuiteTiny PROPERTIES RUN_SERIAL TRUE)

# M-002-S3-nqlr: cli_recovery_time.sh with 30 ops kills the shell with kill -9
# (status 137) and prints one recovery line with confirmed=30, users equal to
# loaded plus added and index=ok. A graphstore whose shell prints added lines
# without storing them, and one whose verify fails after the shell started,
# each make the script print a FAIL line and exit 1.
graphstore_bench_tools_test(M_002_S3_sxcl_cliRecoverySmoke M-002-S3-nqlr [=[
out="$D/run.out"
sh "$S/bench/cli_recovery_time.sh" "$G" "$D/w" 300 900 7 30 > "$out" 2> "$D/run.err"
rc=$?
cat "$out" "$D/run.err"
[ "$rc" -eq 0 ] || { echo "FAIL cli_recovery_time exit $rc"; exit 1; }
first=$(sed -n 1p "$out")
[ "$first" = "args $G $D/w 300 900 7 30" ] || { echo "FAIL first line: $first"; exit 1; }
gen="generated file=$D/w/users.txt users=300 friendships=900 friend_records=1800 seed=7"
gen_no=$(line_no "$gen")
[ -n "$gen_no" ] || { echo "FAIL no line '$gen'"; exit 1; }
machine_before "$gen_no"
mask "$out" | grep -qxF "load file=$D/w/users.txt users=300 friendships=900 friend_records=1800 read_us=T store_us=T" || { echo "FAIL no load line for the generated file"; exit 1; }
want="recovery confirmed=30 users=315 expected_users=315 friend_records=1830 expected_friend_records=1830 index=ok"
[ "$(grep -c '^recovery ' "$out")" -eq 1 ] || { echo "FAIL recovery lines: $(grep -c '^recovery ' "$out"), want 1"; exit 1; }
rec_no=$(line_no "$want")
[ -n "$rec_no" ] || { echo "FAIL recovery line: $(grep '^recovery ' "$out"), want '$want'"; exit 1; }
st_no=$(grep -nE '^stats users=315 friend_records=1830 data_pages=[0-9]+ index_pages=[0-9]+$' "$out" | sed -n 1p | cut -d: -f1)
[ -n "$st_no" ] || { echo "FAIL no reopen stats line with users=315 friend_records=1830"; exit 1; }
op_no=$((st_no + 1))
sed -n "${op_no}p" "$out" | grep -qxE 'open open_us=[0-9]+ records_replayed=[0-9]+ images_applied=[0-9]+ pages_repaired=[0-9]+ torn_bytes_cut=[0-9]+ index_rebuilt=[01]' ||
  { echo "FAIL the line after the reopen stats line is not its open line"; exit 1; }
[ "$rec_no" -gt "$st_no" ] || { echo "FAIL recovery line is not after the reopen stats line"; exit 1; }
sed -n "$((st_no + 1)),${rec_no}p" "$out" | grep -qx 'verify index=ok' || { echo "FAIL no verify index=ok line between the reopen stats and the recovery line"; exit 1; }
grep -q '^FAIL' "$out" "$D/run.err" && { echo "FAIL cli_recovery_time printed a failure"; exit 1; }

# A shell that prints added lines but stores nothing: the reopen lacks them.
cat > "$D/fake_shell" << EOF
#!/bin/sh
if [ "\$1" = shell ]; then
  u=0
  while IFS= read -r l; do
    case \$l in
      add-user*) echo "added user id=\$((300 + u))"; u=\$((u + 1)) ;;
      add-friend*) set -- \$l; echo "added friendship a=\$2 b=\$3" ;;
    esac
  done
  exit 0
fi
exec "$G" "\$@"
EOF
chmod +x "$D/fake_shell" || { echo "FAIL chmod"; exit 1; }
sh "$S/bench/cli_recovery_time.sh" "$D/fake_shell" "$D/f" 300 900 7 30 > "$D/f.out" 2> "$D/f.err"
rc=$?
masked "$D/f.out" "$D/f.err"
[ "$rc" -eq 1 ] || { echo "FAIL cli_recovery_time with lost changes exit $rc, want 1"; exit 1; }
grep -q '^FAIL' "$D/f.out" "$D/f.err" || { echo "FAIL cli_recovery_time printed no FAIL line for lost changes"; exit 1; }
grep -q '^recovery .*index=ok' "$D/f.out" && { echo "FAIL cli_recovery_time printed a recovery line for lost changes"; exit 1; }

# A verify that fails once the shell has started: the FAIL line names its
# message.
cat > "$D/fake_verify" << EOF
#!/bin/sh
if [ "\$1" = shell ]; then : > "$D/shell_started"; fi
if [ "\$1" = verify ] && [ -e "$D/shell_started" ]; then
  echo "bench-fake-verify-message page 3" >&2
  exit 4
fi
exec "$G" "\$@"
EOF
chmod +x "$D/fake_verify" || { echo "FAIL chmod"; exit 1; }
sh "$S/bench/cli_recovery_time.sh" "$D/fake_verify" "$D/v" 300 900 7 30 > "$D/v.out" 2> "$D/v.err"
rc=$?
masked "$D/v.out" "$D/v.err"
[ -e "$D/shell_started" ] || { echo "FAIL cli_recovery_time never started a shell"; exit 1; }
[ "$rc" -eq 1 ] || { echo "FAIL cli_recovery_time with a failed verify exit $rc, want 1"; exit 1; }
grep -h '^FAIL' "$D/v.out" "$D/v.err" | grep -qF 'bench-fake-verify-message page 3' || { echo "FAIL no FAIL line naming the verify message"; exit 1; }
echo "M-002-S3-nqlr PASS"
]=])

# M-002-S4-nqlr: bench_suite.sh, graph_time.sh, cli_load_time.sh and
# cli_recovery_time.sh refuse a non-empty workdir or outdir with exit 2,
# name it on stderr and leave its entries and bytes unchanged.
graphstore_bench_tools_test(M_002_S4_sxcl_nonEmptyDirsRefused M-002-S4-nqlr [=[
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
  grep -qxF "$me: refusing non-empty $kind $K" "$D/r.err" || { echo "FAIL $me stderr lacks '$me: refusing non-empty $kind $K'"; exit 1; }
  [ "$(snap "$K")" = "$before_snap" ] || { echo "FAIL $me changed the entries or bytes of $K"; exit 1; }
}
refused graph_time.sh workdir "$GB" "$K" 300 900 20 5 7
refused cli_load_time.sh workdir "$G" "$K" 300 900 7
refused cli_recovery_time.sh workdir "$G" "$K" 300 900 7 30
refused bench_suite.sh workdir "$B" "$K" "$D/o1" $SUITE_TINY
mkdir -p -- "$D/e" || { echo "FAIL setup"; exit 1; }
refused bench_suite.sh outdir "$B" "$D/e" "$K" $SUITE_TINY
echo "M-002-S4-nqlr PASS"
]=])

# M-002-S5-nqlr: graph_time.sh with 0 slow queries prints query lines for
# path and groups only; cli_load_time.sh prints the generate, load, reopen
# stats and open and verify lines with the load counts equal to the generate
# counts, and a load line that differs from the generate line is a FAIL with
# exit 1.
graphstore_bench_tools_test(M_002_S5_sxcl_linearOnlyAndLoadCounts M-002-S5-nqlr [=[
out="$D/g.out"
sh "$S/bench/graph_time.sh" "$GB" "$D/g" 300 900 20 0 7 > "$out" 2> "$D/g.err"
rc=$?
cat "$out" "$D/g.err"
[ "$rc" -eq 0 ] || { echo "FAIL graph_time --slow-queries 0 exit $rc"; exit 1; }
loaded_open 300 900
query_line path 20 "$open_no"
query_line groups 20 "$open_no"
grep -qE '^query kind=(suggest|distance) ' "$out" && { echo "FAIL graph_time with 0 slow queries printed a suggest or distance line"; exit 1; }
[ "$(grep -c '^query ' "$out")" -eq 2 ] || { echo "FAIL query lines: $(grep -c '^query ' "$out"), want 2"; exit 1; }

out="$D/l.out"
sh "$S/bench/cli_load_time.sh" "$G" "$D/l" 300 900 7 > "$out" 2> "$D/l.err"
rc=$?
cat "$out" "$D/l.err"
[ "$rc" -eq 0 ] || { echo "FAIL cli_load_time exit $rc"; exit 1; }
first=$(sed -n 1p "$out")
[ "$first" = "args $G $D/l 300 900 7" ] || { echo "FAIL first line: $first"; exit 1; }
gen="generated file=$D/l/users.txt users=300 friendships=900 friend_records=1800 seed=7"
gen_no=$(line_no "$gen")
[ -n "$gen_no" ] || { echo "FAIL no line '$gen'"; exit 1; }
[ "$(grep -c '^generated ' "$out")" -eq 1 ] || { echo "FAIL more than one generated line"; exit 1; }
machine_before "$gen_no"
mask "$out" > "$D/l.masked"
load_no=$(grep -n -x -F "load file=$D/l/users.txt users=300 friendships=900 friend_records=1800 read_us=T store_us=T" "$D/l.masked" | sed -n 1p | cut -d: -f1)
[ -n "$load_no" ] || { echo "FAIL no load line with users=300 friendships=900"; exit 1; }
[ "$(grep -c '^load ' "$out")" -eq 1 ] || { echo "FAIL more than one load line"; exit 1; }
[ "$load_no" -gt "$gen_no" ] || { echo "FAIL load line is not after the generated line"; exit 1; }
st_no=$(grep -nE '^stats users=300 friend_records=1800 data_pages=[0-9]+ index_pages=[0-9]+$' "$out" | sed -n 1p | cut -d: -f1)
[ -n "$st_no" ] || { echo "FAIL no stats line with users=300 friend_records=1800"; exit 1; }
[ "$st_no" -gt "$load_no" ] || { echo "FAIL stats line is not after the load line"; exit 1; }
sed -n "$((st_no + 1))p" "$out" | grep -qxE 'open open_us=[0-9]+ records_replayed=[0-9]+ images_applied=[0-9]+ pages_repaired=[0-9]+ torn_bytes_cut=[0-9]+ index_rebuilt=[01]' ||
  { echo "FAIL the line after the stats line is not its open line"; exit 1; }
ver_no=$(grep -n -x 'verify index=ok' "$out" | sed -n 1p | cut -d: -f1)
[ -n "$ver_no" ] || { echo "FAIL no verify index=ok line"; exit 1; }
[ "$ver_no" -gt "$((st_no + 1))" ] || { echo "FAIL verify line is not after the open line"; exit 1; }

# A load whose users count differs from the generate line.
cat > "$D/fake_load" << EOF
#!/bin/sh
if [ "\$1" = load ]; then
  "$G" "\$@" > "$D/fake_load.out"; st=\$?
  sed 's/ users=300 / users=299 /' "$D/fake_load.out"
  exit \$st
fi
exec "$G" "\$@"
EOF
chmod +x "$D/fake_load" || { echo "FAIL chmod"; exit 1; }
sh "$S/bench/cli_load_time.sh" "$D/fake_load" "$D/m" 300 900 7 > "$D/m.out" 2> "$D/m.err"
rc=$?
masked "$D/m.out" "$D/m.err"
grep -q '^load .* users=299 ' "$D/m.out" || { echo "FAIL cli_load_time did not print the differing load line"; exit 1; }
[ "$rc" -eq 1 ] || { echo "FAIL cli_load_time with differing load counts exit $rc, want 1"; exit 1; }
grep -q '^FAIL' "$D/m.out" "$D/m.err" || { echo "FAIL cli_load_time printed no FAIL line for differing load counts"; exit 1; }
echo "M-002-S5-nqlr PASS"
]=])

# M-002-S6-nqlr: a missing, unknown or repeated flag, a non-numeric value, a
# script value with a leading zero (07), friendships above the pair count,
# --queries 0, --slow-queries above --queries, or cli_recovery_time.sh ops
# of 0 or 4097 make graphstore_graph_bench and each script exit 2 with a
# usage line on stderr and create no file or directory (PD-021).
graphstore_bench_tools_test(M_002_S6_sxcl_badArgsRefused M-002-S6-nqlr [=[
X="$D/x"; O="$D/xo"
# label, then the command
refused() {
  label=$1; shift
  "$@" > "$D/r.out" 2> "$D/r.err"
  rc=$?
  cat "$D/r.out" "$D/r.err"
  [ "$rc" -eq 2 ] || { echo "FAIL $label exit $rc, want 2"; exit 1; }
  grep -q 'usage' "$D/r.err" || { echo "FAIL $label stderr has no usage line"; exit 1; }
  [ ! -e "$X" ] || { echo "FAIL $label created $X"; exit 1; }
  [ ! -e "$O" ] || { echo "FAIL $label created $O"; exit 1; }
}
refused "bench missing --seed" "$GB" "$X" --users 10 --friendships 5 --queries 5 --slow-queries 2
refused "bench unknown flag" "$GB" "$X" --users 10 --friendships 5 --queries 5 --slow-queries 2 --seed 7 --bogus 1
refused "bench repeated flag" "$GB" "$X" --users 10 --friendships 5 --queries 5 --slow-queries 2 --seed 7 --users 10
refused "bench non-numeric value" "$GB" "$X" --users ten --friendships 5 --queries 5 --slow-queries 2 --seed 7
refused "bench friendships above the pair count" "$GB" "$X" --users 4 --friendships 7 --queries 5 --slow-queries 2 --seed 7
refused "bench --queries 0" "$GB" "$X" --users 10 --friendships 5 --queries 0 --slow-queries 0 --seed 7
refused "bench --slow-queries above --queries" "$GB" "$X" --users 10 --friendships 5 --queries 5 --slow-queries 6 --seed 7
T="$S/bench/graph_time.sh"
refused "graph_time missing argument" sh "$T" "$GB" "$X" 10 5 5 2
refused "graph_time non-numeric" sh "$T" "$GB" "$X" 10 five 5 2 7
refused "graph_time leading zero" sh "$T" "$GB" "$X" 10 5 5 2 07
refused "graph_time friendships above the pair count" sh "$T" "$GB" "$X" 4 7 5 2 7
refused "graph_time queries 0" sh "$T" "$GB" "$X" 10 5 0 0 7
refused "graph_time slow-queries above queries" sh "$T" "$GB" "$X" 10 5 5 6 7
L="$S/bench/cli_load_time.sh"
refused "cli_load_time missing argument" sh "$L" "$G" "$X" 10 5
refused "cli_load_time non-numeric" sh "$L" "$G" "$X" 10 5 seven
refused "cli_load_time leading zero" sh "$L" "$G" "$X" 10 05 7
refused "cli_load_time friendships above the pair count" sh "$L" "$G" "$X" 4 7 7
C="$S/bench/cli_recovery_time.sh"
refused "cli_recovery_time missing argument" sh "$C" "$G" "$X" 10 5 7
refused "cli_recovery_time non-numeric" sh "$C" "$G" "$X" 10 5 7 x
refused "cli_recovery_time leading zero" sh "$C" "$G" "$X" 10 5 07 3
refused "cli_recovery_time friendships above the pair count" sh "$C" "$G" "$X" 4 7 7 3
refused "cli_recovery_time ops 0" sh "$C" "$G" "$X" 10 5 7 0
refused "cli_recovery_time ops 4097" sh "$C" "$G" "$X" 10 5 7 4097
U="$S/bench/bench_suite.sh"
F="--users 10 --friendships 5 --lookups 5 --thread-lookups 5 --seed 7 --recovery-ops 3 --recovery-repeats 1 --small-users 6 --small-friendships 4 --queries 5"
refused "bench_suite missing flag" sh "$U" "$B" "$X" "$O" $F
refused "bench_suite unknown flag" sh "$U" "$B" "$X" "$O" $F --slow-queries 2 --bogus 1
refused "bench_suite repeated flag" sh "$U" "$B" "$X" "$O" $F --slow-queries 2 --seed 7
refused "bench_suite non-numeric" sh "$U" "$B" "$X" "$O" $F --slow-queries two
refused "bench_suite leading zero" sh "$U" "$B" "$X" "$O" $F --slow-queries 02
refused "bench_suite friendships above the pair count" sh "$U" "$B" "$X" "$O" --users 4 --friendships 7 --lookups 5 --thread-lookups 5 --seed 7 --recovery-ops 3 --recovery-repeats 1 --small-users 6 --small-friendships 4 --queries 5 --slow-queries 2
refused "bench_suite queries 0" sh "$U" "$B" "$X" "$O" --users 10 --friendships 5 --lookups 5 --thread-lookups 5 --seed 7 --recovery-ops 3 --recovery-repeats 1 --small-users 6 --small-friendships 4 --queries 0 --slow-queries 0
refused "bench_suite slow-queries above queries" sh "$U" "$B" "$X" "$O" $F --slow-queries 6
echo "M-002-S6-nqlr PASS"
]=])

# M-002-S7-nqlr: bench_suite.sh with a build dir that holds every binary but
# graphstore_graph_bench exits 1, records 'step graph-large exit=<code>' in
# m6-suite.txt, names the failed step on stderr and runs no later step.
graphstore_bench_tools_test(M_002_S7_sxcl_failedStepNamed M-002-S7-nqlr [=[
C="$D/b"; O="$D/o"
mkdir -p -- "$C/tools/cli" "$C/tools/lookup" "$C/tools/crash" "$C/tools/bench" || { echo "FAIL setup"; exit 1; }
cp "$B/tools/cli/graphstore" "$C/tools/cli/" &&
  cp "$B/tools/lookup/graphstore_lookup" "$B/tools/lookup/graphstore_read_threads" "$C/tools/lookup/" &&
  cp "$B/tools/crash/graphstore_crash" "$C/tools/crash/" || { echo "FAIL copying the binaries"; exit 1; }
args="--users 60 --friendships 150 --lookups 20 --thread-lookups 40 --seed 3 --recovery-ops 5 --recovery-repeats 1 --small-users 20 --small-friendships 30 --queries 5 --slow-queries 2"
sh "$S/bench/bench_suite.sh" "$C" "$D/w" "$O" $args > "$D/run.out" 2> "$D/run.err"
rc=$?
masked "$D/run.out" "$D/run.err"
for f in "$O"/m6-*.txt; do [ -f "$f" ] && { echo "--- $f"; masked "$f"; }; done
[ "$rc" -eq 1 ] || { echo "FAIL bench_suite with no graph bench exit $rc, want 1"; exit 1; }
[ "$(sed -n 1p "$O/m6-suite.txt")" = "args $C $D/w $O $args" ] || { echo "FAIL m6-suite.txt args line"; exit 1; }
want="step load exit=0
step lookup-time exit=0
step read-threads exit=0
step recovery-time exit=0
step recovery-large exit=0"
[ "$(sed -n '2,6p' "$O/m6-suite.txt")" = "$want" ] || { echo "FAIL m6-suite.txt lacks the five passing steps before graph-large"; exit 1; }
last=$(sed -n 7p "$O/m6-suite.txt")
code=$(printf '%s\n' "$last" | sed -n 's/^step graph-large exit=\([0-9]*\)$/\1/p')
[ -n "$code" ] && [ "$code" -ne 0 ] || { echo "FAIL m6-suite.txt line 7 '$last', want 'step graph-large exit=<nonzero>'"; exit 1; }
[ "$(grep -c . "$O/m6-suite.txt")" -eq 7 ] || { echo "FAIL m6-suite.txt holds a line after the failed step"; exit 1; }
grep -qxF "bench_suite.sh: step graph-large failed with exit $code" "$D/run.err" || { echo "FAIL stderr lacks 'bench_suite.sh: step graph-large failed with exit $code'"; exit 1; }
[ ! -e "$O/m6-graph-small.txt" ] || { echo "FAIL bench_suite ran graph-small after graph-large failed"; exit 1; }
echo "M-002-S7-nqlr PASS"
]=])

# M-002-S8-nqlr: (property) for seeds 1 to 5 two graph_time.sh runs print
# identical loaded lines and identical hash values per kind, and the loaded
# counts equal those graphstore generate prints for the same seed.
graphstore_bench_tools_test(M_002_S8_sxcl_seededRepeatable M-002-S8-nqlr [=[
for seed in 1 2 3 4 5; do
  for run in a b; do
    out="$D/$seed$run.out"
    sh "$S/bench/graph_time.sh" "$GB" "$D/w$seed$run" 60 150 10 3 "$seed" > "$out" 2> "$D/$seed$run.err"
    rc=$?
    cat "$out" "$D/$seed$run.err"
    [ "$rc" -eq 0 ] || { echo "FAIL graph_time seed $seed run $run exit $rc"; exit 1; }
    loaded_open 60 150
    for kind in path groups suggest distance; do
      n=10; [ "$kind" = suggest ] || [ "$kind" = distance ] && n=3
      query_line "$kind" "$n" "$open_no"
      eval "h_${run}_$kind=\$(v hash \"\$qline\")"
    done
    eval "l_$run=\$(grep '^loaded ' \"\$out\")"
  done
  [ "$l_a" = "$l_b" ] || { echo "FAIL seed $seed loaded lines differ: '$l_a' vs '$l_b'"; exit 1; }
  for kind in path groups suggest distance; do
    eval "ha=\$h_a_$kind; hb=\$h_b_$kind"
    [ "$ha" = "$hb" ] || { echo "FAIL seed $seed kind=$kind hash $ha vs $hb"; exit 1; }
  done
  "$G" generate "$D/gen$seed.txt" --users 60 --friendships 150 --seed "$seed" > "$D/gen$seed.out" 2>&1
  rc=$?
  cat "$D/gen$seed.out"
  [ "$rc" -eq 0 ] || { echo "FAIL graphstore generate seed $seed exit $rc"; exit 1; }
  gline=$(grep '^generated ' "$D/gen$seed.out")
  for key in users friendships friend_records; do
    [ "$(v "$key" "$l_a")" = "$(v "$key" "$gline")" ] && [ -n "$(v "$key" "$gline")" ] ||
      { echo "FAIL seed $seed loaded $key=$(v "$key" "$l_a") is not generate's $key=$(v "$key" "$gline")"; exit 1; }
  done
done
echo "M-002-S8-nqlr PASS"
]=])

# M-002-S9-nqlr: the locked crash, index_tools and concurrency_tools smokes
# pass in a nested ctest, 19 of 19 (PD-018); the M-003 meta tests
# M_003_S6_jjoa and M-003-S9-dsru are left out so nesting stays two deep.
# tools/lookup and tools/crash match their committed checksums in
# locked_tools.cksum, and every angle include under tools/bench is a standard
# or allow-listed OS header. RUN_SERIAL keeps the nested smokes from sharing
# work dirs with a parallel run of the same tests.
graphstore_bench_tools_test(M_002_S9_sxcl_lockedToolSmokesPass M-002-S9-nqlr [=[
CT=$6; LOCK=$7
"$CT" --test-dir "$B" -R '^(M_003_S([5-9]|10)_rzxd_|M_003_S[1-5]_jjoa_|M-003-S[1-8]-dsru_)' --no-tests=error --output-on-failure > "$D/nested.txt" 2>&1
rc=$?
cat "$D/nested.txt"
if grep -q ThreadSanitizer "$D/nested.txt"; then echo "FAIL ThreadSanitizer report in output"; exit 1; fi
[ "$rc" -eq 0 ] || { echo "FAIL locked tool smokes exit $rc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 19$' "$D/nested.txt" || { echo "FAIL not 19 of 19 locked tool smokes passed"; exit 1; }
got=$(cd "$S" && for f in lookup/* crash/*; do [ -f "$f" ] && printf '%s %s\n' "$f" "$(cksum < "$f")"; done)
[ "$got" = "$(cat "$LOCK")" ] || { echo "FAIL tools/lookup or tools/crash differ from locked_tools.cksum"; printf '%s\n' "$got"; exit 1; }
mkdir -p -- "$D/angle" || { echo "FAIL mkdir"; exit 1; }
for f in "$S"/bench/*.h "$S"/bench/*.cpp; do
  [ -f "$f" ] || continue
  grep '^[[:space:]]*#[[:space:]]*include[[:space:]]*<' "$f" > "$D/angle/${f##*/}"
done
sh "$S/ci/check_std_only.sh" "$D/angle" || { echo "FAIL tools/bench angle include outside the allow-list"; exit 1; }
echo "M-002-S9-nqlr PASS"
]=] ${CMAKE_CTEST_COMMAND} ${CMAKE_CURRENT_SOURCE_DIR}/locked_tools.cksum)
set_tests_properties(M_002_S9_sxcl_lockedToolSmokesPass PROPERTIES
  TIMEOUT 1200
  RUN_SERIAL TRUE)
