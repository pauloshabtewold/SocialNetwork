include(GoogleTest)

# In-process tests of the wire protocol and of Server over loopback against
# runCommand on a store loaded from tests/data.
add_executable(graphstore_server_tests protocol_test.cpp server_core_test.cpp)
target_link_libraries(graphstore_server_tests PRIVATE graphstore_server_core GTest::gtest_main)
string(REPLACE ";" "," graphstore_server_tests_sanitize "${GRAPHSTORE_SANITIZE}")
target_compile_definitions(graphstore_server_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data"
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_server_tests_sanitize}"
)
graphstore_target_warnings(graphstore_server_tests)
gtest_discover_tests(graphstore_server_tests)

# Shell checks for tools/server. Each test runs
# sh -c '<script>' sh R D [extra] with R the repo root and D the test's own
# work dir under this build dir (removed and recreated first). A passing
# script ends with a '<id> PASS' line; a failed check prints a line starting
# with FAIL.
function(graphstore_server_tools_test name id script)
  add_test(NAME ${name}
    COMMAND sh -c "${graphstore_server_prelude}${script}" sh
      ${PROJECT_SOURCE_DIR}
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${ARGN}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 300
    PASS_REGULAR_EXPRESSION "${id} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()

set(graphstore_server_prelude [=[
R=$1; D=$2
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
]=])

# M-001-S3-gjiu normal: every angle include under tools/server is a standard
# header, on the check_std_only.sh list, or one of sys/socket.h netinet/in.h
# netinet/tcp.h arpa/inet.h poll.h signal.h, and sh tools/ci/check_std_only.sh
# src passes.
graphstore_server_tools_test(M8_1S3_includeAllowList_M_001_S3_gjiu M-001-S3-gjiu [=[
cd "$R" || { echo "FAIL cd $R"; exit 1; }
mkdir -p "$D/angle" || { echo "FAIL mkdir"; exit 1; }
count=0
for f in tools/server/*.h tools/server/*.cpp; do
  [ -f "$f" ] || continue
  grep '^[[:space:]]*#[[:space:]]*include[[:space:]]*<' "$f" \
    | grep -v -E '<(sys/socket\.h|netinet/in\.h|netinet/tcp\.h|arpa/inet\.h|poll\.h|signal\.h)>' \
    > "$D/angle/${f##*/}"
  count=$((count + 1))
done
[ "$count" -ge 6 ] || { echo "FAIL tools/server holds $count source files"; exit 1; }
sh tools/ci/check_std_only.sh "$D/angle" || { echo "FAIL tools/server angle include outside the allow-list"; exit 1; }
sh tools/ci/check_std_only.sh src || { echo "FAIL check_std_only.sh src"; exit 1; }
echo "M-001-S3-gjiu PASS"
]=])

# M-001-S11-gjiu keep: the tests/cli_tools gtests (graphstore_cli_tests and
# graphstore_cli_missing_store_tests) and the M_001 smokes pass unchanged with
# the store checks living in graphstore_cli_core: all 24 of them run and pass.
graphstore_server_tools_test(M_001_S11_gjiu_cliStoreChecksUnchanged M-001-S11-gjiu [=[
C=$3; B=$4
"$C" --test-dir "$B" -R '^(CliCommands[.].*|CliProperty[.].*|MissingStore[.].*|M_001_S[0-9]+_sxcl_[A-Za-z0-9]+)$' --no-tests=error --output-on-failure > "$D/cli.txt" 2>&1
crc=$?
cat "$D/cli.txt"
[ "$crc" -eq 0 ] || { echo "FAIL tests/cli_tools tests exit $crc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 24$' "$D/cli.txt" || { echo "FAIL not 24 of 24 tests/cli_tools tests passed"; exit 1; }
echo "M-001-S11-gjiu PASS"
]=] ${CMAKE_CTEST_COMMAND} ${CMAKE_BINARY_DIR})
# RUN_SERIAL keeps the nested ctest (which runs M_001_S9_sxcl_stdOnlyAndSrcLocks
# and its own nested ctest) from sharing work dirs with a parallel run of the
# same tests under ctest -j.
set_tests_properties(M_001_S11_gjiu_cliStoreChecksUnchanged PROPERTIES RUN_SERIAL TRUE)

# Helpers for the graphstore_server and graphstore_client smokes, prepended
# after the shared prelude by graphstore_server_smoke, which passes
# sh -c '<script>' sh R D SV CL G with SV, CL and G the graphstore_server,
# graphstore_client and graphstore binaries.
#   run P [args]   runs P with stdin from $IN (default /dev/null), stdout and
#                  stderr in $D/out and $D/err, bounded to 60 s; sets rc
#   wait_pid P     waits up to 60 s for background pid P, then kill -9; sets
#                  wrc to its exit status, or hung
#   wait_for F E N waits up to 60 s for N lines of F matching the regex E
#   start_server   runs graphstore_server in the background with stdout and
#                  stderr in $D/server-<n>.out/.err, waits up to 60 s (TSan
#                  start-up) for its listening line, sets PORT, SPID and SN
#   stop_server S  sends signal S to the last started server, waits, checks
#                  exit 0 and one stopped line
#   finish         SIGTERMs and reaps every server still running, kills and
#                  reaps the other background processes, prints every server
#                  stderr and a FAIL line for a ThreadSanitizer report or an
#                  exit other than 0 or the 137 of the test's own kill -9
#   fail M         prints 'FAIL M', the last run's output, then runs finish
set(graphstore_server_smoke_prelude [=[
SV=$3; CL=$4; G=$5
S="$D/store.gsdb"
F="$R/tests/data/small_users.txt"
NS=0; BG=""
trap '' PIPE
show() {
  echo "--- stdout"; cat "$D/out" 2>/dev/null
  echo "--- stderr"; cat "$D/err" 2>/dev/null
}
mask() { sed -E 's/(lookup_ns|open_us)=[0-9]+/\1=T/g' "$1"; }
wait_pid() {
  wp_i=0
  while kill -0 "$1" 2>/dev/null; do
    wp_i=$((wp_i + 1))
    if [ "$wp_i" -gt 600 ]; then
      kill -9 "$1" 2>/dev/null; wait "$1" 2>/dev/null; wrc=hung; return 1
    fi
    sleep 0.1
  done
  wait "$1"; wrc=$?
}
finish() {
  fin_bad=0
  exec 3>&- 4>&-
  for fin_p in $BG; do kill -9 "$fin_p" 2>/dev/null; wait "$fin_p" 2>/dev/null; done
  BG=""
  fin_n=1
  while [ "$fin_n" -le "$NS" ]; do
    if [ ! -f "$D/server-$fin_n.rc" ]; then
      fin_p=$(cat "$D/server-$fin_n.pid")
      kill -TERM "$fin_p" 2>/dev/null
      wait_pid "$fin_p"; echo "$wrc" > "$D/server-$fin_n.rc"
    fi
    fin_rc=$(cat "$D/server-$fin_n.rc")
    echo "--- server $fin_n stderr"; cat "$D/server-$fin_n.err"
    if grep -q ThreadSanitizer "$D/server-$fin_n.err"; then
      echo "FAIL server $fin_n stderr holds a ThreadSanitizer report"; fin_bad=1
    fi
    case "$fin_rc" in
      0) ;;
      137) [ -f "$D/server-$fin_n.kill9" ] ||
             { echo "FAIL server $fin_n exit 137 without the test's own kill -9"; fin_bad=1; } ;;
      *) echo "FAIL server $fin_n exit $fin_rc, want 0"; fin_bad=1 ;;
    esac
    fin_n=$((fin_n + 1))
  done
  return "$fin_bad"
}
fail() { echo "FAIL $*"; show; finish; exit 1; }
run() {
  "$@" < "${IN:-/dev/null}" > "$D/out" 2> "$D/err" &
  run_p=$!
  wait_pid "$run_p"
  [ "$wrc" = hung ] && fail "$* still running after 60 s"
  rc=$wrc
  if grep -q ThreadSanitizer "$D/err"; then cat "$D/err"; fail "$* stderr holds a ThreadSanitizer report"; fi
}
want_rc() { [ "$rc" -eq "$1" ] || fail "$2: exit $rc, want $1"; }
want_out() {
  wo_got=$(mask "$D/out")
  [ "$wo_got" = "$1" ] || fail "$2: stdout '$wo_got', want '$1'"
}
want_err_line() { grep -q -x -F -- "$1" "$D/err" || fail "$2: stderr lacks the line '$1'"; }
want_err() { grep -q -F -- "$1" "$D/err" || fail "$2: stderr lacks '$1'"; }
mkstore() { run "$G" load "$1" "$F"; want_rc 0 "load $1"; }
wait_for() {
  wf_i=0
  while wf_c=$(grep -c -E -- "$2" "$1" 2>/dev/null); [ "${wf_c:-0}" -lt "$3" ]; do
    wf_i=$((wf_i + 1))
    [ "$wf_i" -gt 600 ] && fail "$4: $1 lacks $3 lines matching '$2' after 60 s"
    sleep 0.1
  done
}
start_server() {
  NS=$((NS + 1)); SN=$NS
  "$SV" "$@" > "$D/server-$SN.out" 2> "$D/server-$SN.err" &
  SPID=$!
  echo "$SPID" > "$D/server-$SN.pid"
  ss_i=0
  while :; do
    if [ -s "$D/server-$SN.out" ] && [ -z "$(tail -c 1 "$D/server-$SN.out")" ] &&
       grep -q '^listening ' "$D/server-$SN.out"; then
      break
    fi
    if ! kill -0 "$SPID" 2>/dev/null; then
      wait "$SPID"; echo "$?" > "$D/server-$SN.rc"
      fail "server $SN exited before its listening line; stderr $D/server-$SN.err"
    fi
    ss_i=$((ss_i + 1))
    [ "$ss_i" -gt 600 ] && fail "server $SN printed no listening line in 60 s; stderr $D/server-$SN.err"
    sleep 0.1
  done
  PORT=$(sed -n 's/^listening host=127\.0\.0\.1 port=\([0-9][0-9]*\) max_connections=[0-9][0-9]*$/\1/p' "$D/server-$SN.out")
  [ -n "$PORT" ] || fail "server $SN listening line: $(cat "$D/server-$SN.out")"
  [ "$PORT" -ge 1 ] && [ "$PORT" -le 65535 ] || fail "server $SN bound port $PORT"
}
stop_server() {
  kill -"$1" "$SPID" || fail "kill -$1 server $SN"
  wait_pid "$SPID"; echo "$wrc" > "$D/server-$SN.rc"
  [ "$wrc" = 0 ] || fail "server $SN exit $wrc after SIG$1, want 0"
  [ "$(grep -c -E '^stopped connections=[0-9]+ requests=[0-9]+$' "$D/server-$SN.out")" -eq 1 ] ||
    fail "server $SN stdout holds not exactly one stopped line: $(cat "$D/server-$SN.out")"
}
kill9_server() {
  : > "$D/server-$SN.kill9"
  kill -9 "$SPID"
  wait_pid "$SPID"; echo "$wrc" > "$D/server-$SN.rc"
}
]=])

function(graphstore_server_smoke name id script)
  graphstore_server_tools_test(${name} ${id} "${graphstore_server_smoke_prelude}${script}"
    $<TARGET_FILE:graphstore_server>
    $<TARGET_FILE:graphstore_client>
    $<TARGET_FILE:graphstore>)
endfunction()

# M-002-S1-gjiu normal: graphstore_server info prints the four info lines;
# graphstore path 0 5, user 2 and stats are recorded before the server starts;
# the server on that store with --port 0 prints one listening line; the client
# gives the same stdout, stderr and codes with lookup_ns and open_us masked;
# add-user through the client prints an added user line; SIGTERM stops the
# server with one stopped line and exit 0; graphstore user <new id> then finds
# the added name.
graphstore_server_smoke(M8_2S1_serverAndClientOneShot_M-002-S1-gjiu M-002-S1-gjiu [=[
run "$SV" info; want_rc 0 "graphstore_server info"
[ "$(grep -c . "$D/out")" -eq 4 ] || fail "graphstore_server info prints not 4 lines"
sed -n 1p "$D/out" | grep -qE '^info compiler=.+$' || fail "info compiler line"
sed -n 2p "$D/out" | grep -qE '^info build_type=' || fail "info build_type line"
sed -n 3p "$D/out" | grep -qE '^info sanitizers=.+$' || fail "info sanitizers line"
sed -n 4p "$D/out" | grep -qE '^info ndebug=(yes|no)$' || fail "info ndebug line"
mkstore "$S"
n=0
for c in "path 0 5" "user 2" "stats"; do
  n=$((n + 1))
  set -- $c
  cmd=$1; shift
  run "$G" "$cmd" "$S" "$@"
  mask "$D/out" > "$D/base-$n.out"; cp "$D/err" "$D/base-$n.err"; echo "$rc" > "$D/base-$n.rc"
done
[ "$(cat "$D/base-1.rc")" -eq 0 ] || fail "graphstore path 0 5 baseline exit"
start_server "$S" --port 0
[ "$(grep -c . "$D/server-$SN.out")" -eq 1 ] || fail "server stdout before any connection: $(cat "$D/server-$SN.out")"
grep -qxE "listening host=127\.0\.0\.1 port=$PORT max_connections=64" "$D/server-$SN.out" ||
  fail "listening line: $(cat "$D/server-$SN.out")"
n=0
for c in "path 0 5" "user 2" "stats"; do
  n=$((n + 1))
  run "$CL" --port "$PORT" $c
  [ "$rc" -eq "$(cat "$D/base-$n.rc")" ] || fail "client $c: exit $rc, want $(cat "$D/base-$n.rc")"
  mask "$D/out" > "$D/net-$n.out"
  cmp -s "$D/net-$n.out" "$D/base-$n.out" || { diff "$D/base-$n.out" "$D/net-$n.out"; fail "client $c stdout differs from graphstore $c"; }
  cmp -s "$D/err" "$D/base-$n.err" || { diff "$D/base-$n.err" "$D/err"; fail "client $c stderr differs from graphstore $c"; }
done
run "$CL" --port "$PORT" add-user Hal Brook 1985 54321; want_rc 0 "client add-user"
grep -qxE 'added user id=[0-9]+' "$D/out" || fail "client add-user stdout"
[ "$(grep -c . "$D/out")" -eq 1 ] || fail "client add-user prints not 1 line"
newid=$(sed -n 's/^added user id=\([0-9][0-9]*\)$/\1/p' "$D/out")
stop_server TERM
run "$G" user "$S" "$newid"; want_rc 0 "graphstore user $newid after the server stopped"
grep -qE "^user id=$newid .* name=Hal Brook$" "$D/out" || fail "graphstore user $newid lacks the added name"
finish || exit 1
echo "M-002-S1-gjiu PASS"
]=])

# M-002-S2-gjiu normal: a stdin session of a blank line, '# note', friends 2,
# friends 99, quit and stats prints only the friends 2 line on stdout and
# 'error friends: unknown user 99' on stderr, exits 1, and the server's
# stopped line counts 2 requests.
graphstore_server_smoke(M8_2S2_clientStdinSession_M-002-S2-gjiu M-002-S2-gjiu [=[
mkstore "$S"
start_server "$S" --port 0
printf '\n# note\nfriends 2\nfriends 99\nquit\nstats\n' > "$D/session.in"
IN="$D/session.in" run "$CL" --port "$PORT"; IN=
want_rc 1 "client stdin session"
want_out "friends id=2 path=index count=3 ids=0,3,4" "client stdin session"
[ "$(cat "$D/err")" = "error friends: unknown user 99" ] || fail "client stdin session stderr"
stop_server TERM
grep -qE '^stopped connections=[0-9]+ requests=2$' "$D/server-$SN.out" ||
  fail "stopped line does not count 2 requests: $(cat "$D/server-$SN.out")"
finish || exit 1
echo "M-002-S2-gjiu PASS"
]=])

# M-002-S3-gjiu edge: with --max-connections 1 and a stdin client held open
# through a fifo, a one-shot client exits 5 with the busy line naming the cap
# and the held client still answers stats.
graphstore_server_smoke(M8_2S3_busyAtCap_M-002-S3-gjiu M-002-S3-gjiu [=[
mkstore "$S"
start_server "$S" --port 0 --max-connections 1
grep -qxE "listening host=127\.0\.0\.1 port=$PORT max_connections=1" "$D/server-$SN.out" ||
  fail "listening line: $(cat "$D/server-$SN.out")"
mkfifo "$D/held.in" || fail "mkfifo"
"$CL" --port "$PORT" < "$D/held.in" > "$D/held.out" 2> "$D/held.err" &
HP=$!; BG="$BG $HP"
exec 3> "$D/held.in"
echo stats >&3
wait_for "$D/held.out" '^stats users=9 ' 1 "held client first stats"
run "$CL" --port "$PORT" stats; want_rc 5 "client at the cap"
[ "$(cat "$D/err")" = "busy: the server serves at most 1 connections" ] || fail "client at the cap stderr"
[ ! -s "$D/out" ] || fail "client at the cap printed stdout"
echo stats >&3
wait_for "$D/held.out" '^stats users=9 ' 2 "held client stats after the refusal"
exec 3>&-
wait_pid "$HP"; BG=""
[ "$wrc" = 0 ] || { cat "$D/held.err"; fail "held client exit $wrc, want 0"; }
stop_server TERM
finish || exit 1
echo "M-002-S3-gjiu PASS"
]=])

# M-002-S4-gjiu edge: SIGTERM in one run and SIGINT in a second run while a
# stdin client is connected each make the server print its stopped line and
# exit 0; the client exits 6 naming 127.0.0.1:<port>; graphstore stats on the
# store then exits 0. finish fails the smoke on a ThreadSanitizer report in
# any server stderr or a server exit other than 0 or the test's own kill -9.
graphstore_server_smoke(M8_2S4_signalWithOpenClient_M-002-S4-gjiu M-002-S4-gjiu [=[
mkstore "$S"
for sig in TERM INT; do
  start_server "$S" --port 0
  rm -f "$D/held.in"; mkfifo "$D/held.in" || fail "mkfifo"
  "$CL" --port "$PORT" < "$D/held.in" > "$D/held-$sig.out" 2> "$D/held-$sig.err" &
  HP=$!; BG="$BG $HP"
  exec 3> "$D/held.in"
  echo stats >&3
  wait_for "$D/held-$sig.out" '^stats users=9 ' 1 "held client stats before SIG$sig"
  stop_server "$sig"
  echo stats >&3
  exec 3>&-
  wait_pid "$HP"; BG=""
  [ "$wrc" = 6 ] || { cat "$D/held-$sig.err"; fail "held client exit $wrc after SIG$sig, want 6"; }
  grep -qF "127.0.0.1:$PORT" "$D/held-$sig.err" || { cat "$D/held-$sig.err"; fail "held client stderr does not name 127.0.0.1:$PORT"; }
  run "$G" stats "$S"; want_rc 0 "graphstore stats after SIG$sig"
done
finish || exit 1
echo "M-002-S4-gjiu PASS"
]=])

# M-002-S5-gjiu error: graphstore_server exits 4 with the graphstore CLI's
# stderr on a missing store path (creating no file there), on a store whose
# data file is removed while its .wal remains, and on a store a graphstore
# shell holds.
graphstore_server_smoke(M8_2S5_serverRefusesStore_M-002-S5-gjiu M-002-S5-gjiu [=[
M="$D/none.gsdb"
run "$G" stats "$M"; cp "$D/err" "$D/cli.err"
run "$SV" "$M" --port 0; want_rc 4 "server on a missing store"
want_err_line "$M: no store at this path; only load creates a store" "server on a missing store"
cmp -s "$D/err" "$D/cli.err" || { diff "$D/cli.err" "$D/err"; fail "server stderr differs from graphstore's on a missing store"; }
for f in "$M" "$M".*; do [ -e "$f" ] && fail "server on a missing store created $f"; done
L="$D/lost.gsdb"
mkstore "$L"
[ -f "$L.wal" ] || fail "load left no $L.wal"
rm -f -- "$L"
run "$G" stats "$L"; cp "$D/err" "$D/cli.err"
run "$SV" "$L" --port 0; want_rc 4 "server on a store whose data file is gone"
want_err "the data file is missing" "server on a store whose data file is gone"
cmp -s "$D/err" "$D/cli.err" || { diff "$D/cli.err" "$D/err"; fail "server stderr differs from graphstore's on a lost data file"; }
[ ! -e "$L" ] || fail "server on a lost data file created $L"
mkstore "$S"
mkfifo "$D/shell.in" || fail "mkfifo"
"$G" shell "$S" < "$D/shell.in" > "$D/shell.out" 2> "$D/shell.err" &
HP=$!; BG="$BG $HP"
exec 4> "$D/shell.in"
echo stats >&4
wait_for "$D/shell.out" '^stats users=9 ' 1 "graphstore shell holding the store"
run "$G" stats "$S"; cp "$D/err" "$D/cli.err"
run "$SV" "$S" --port 0; want_rc 4 "server on a store a shell holds"
want_err "the store is open in another handle or process" "server on a store a shell holds"
cmp -s "$D/err" "$D/cli.err" || { diff "$D/cli.err" "$D/err"; fail "server stderr differs from graphstore's on a held store"; }
exec 4>&-
wait_pid "$HP"; BG=""
[ "$wrc" = 0 ] || { cat "$D/shell.err"; fail "graphstore shell exit $wrc, want 0"; }
finish || exit 1
echo "M-002-S5-gjiu PASS"
]=])

# M-002-S6-gjiu error: the server and the client with an unknown flag,
# --port 65536 or --host localhost, the server with --max-connections 0 and
# the client with no --port each exit 2 with a usage line on stderr.
graphstore_server_smoke(M8_2S6_usageErrors_M-002-S6-gjiu M-002-S6-gjiu [=[
mkstore "$S"
for a in "--bogus 1" "--port 65536" "--host localhost --port 0" "--max-connections 0 --port 0"; do
  run "$SV" "$S" $a; want_rc 2 "graphstore_server $a"
  grep -qE '^usage: .*graphstore_server' "$D/err" || fail "graphstore_server $a: no usage line on stderr"
done
for a in "--bogus 1 --port 1 stats" "--port 65536 stats" "--host localhost --port 1 stats" "stats"; do
  run "$CL" $a; want_rc 2 "graphstore_client $a"
  grep -qE '^usage: .*graphstore_client' "$D/err" || fail "graphstore_client $a: no usage line on stderr"
done
finish || exit 1
echo "M-002-S6-gjiu PASS"
]=])

# M-002-S7-gjiu error: the client to a port with no listener exits 6 naming
# 127.0.0.1 and that port; client load <file> exits 2 with the refusal line; a
# second server on another store given the port of a running server exits 6
# naming the port and leaves that store closed.
graphstore_server_smoke(M8_2S7_networkErrors_M-002-S7-gjiu M-002-S7-gjiu [=[
mkstore "$S"
start_server "$S" --port 0
FREE=$PORT
stop_server TERM
run "$CL" --port "$FREE" stats; want_rc 6 "client to a port with no listener"
want_err "127.0.0.1:$FREE" "client to a port with no listener"
[ "$(grep -c . "$D/err")" -eq 1 ] || fail "client to a port with no listener prints not 1 stderr line"
start_server "$S" --port 0
run "$CL" --port "$PORT" load "$F"; want_rc 2 "client load"
want_err_line "load: not served over the network; load the store with graphstore load before starting the server" "client load"
T="$D/other.gsdb"
mkstore "$T"
run "$SV" "$T" --port "$PORT"; want_rc 6 "second server on a bound port"
grep -qE "127\.0\.0\.1.*[^0-9]$PORT([^0-9]|$)" "$D/err" || fail "second server stderr does not name 127.0.0.1 and port $PORT"
run "$G" stats "$T"; want_rc 0 "graphstore stats on the second server's store"
stop_server TERM
finish || exit 1
echo "M-002-S7-gjiu PASS"
]=])

# Helpers for the M8_3 smokes, prepended after the server smoke prelude by
# graphstore_server_m8_3_smoke, which passes LG and B after SV, CL and G: the
# graphstore_loadgen binary and the build dir the scripts take as <build-dir>.
#   run_long N P [args]  runs P like run, bounded to N s; on a hang kills P
#                        and every process whose command line names D
#   strays               FAILs when a process whose command line names D is
#                        still running after a script returned, killing it
#   cat_errs DIR         prints every *.err file under DIR and FAILs when one
#                        holds a ThreadSanitizer report
#   snap DIR             prints the file list and checksums under DIR
set(graphstore_server_m8_3_prelude [=[
LG=$6; B=$7
SUITE="$R/tools/server/m8_suite.sh"
LOOP="$R/tools/server/net_kill9_loop.sh"
VERIFY="$R/tools/server/net_kill9_verify.sh"
run_long() {
  rl_max=$(($1 * 10)); shift
  "$@" < /dev/null > "$D/out" 2> "$D/err" &
  rl_p=$!
  rl_i=0
  while kill -0 "$rl_p" 2>/dev/null; do
    rl_i=$((rl_i + 1))
    if [ "$rl_i" -gt "$rl_max" ]; then
      kill -9 "$rl_p" 2>/dev/null; wait "$rl_p" 2>/dev/null
      pkill -9 -f -- "$D/" 2>/dev/null
      fail "$* still running after $((rl_max / 10)) s"
    fi
    sleep 0.1
  done
  wait "$rl_p"; rc=$?
}
strays() {
  st_p=$(pgrep -f -- "$D/" | tr '\n' ' ')
  if [ -n "$st_p" ]; then
    for st_q in $st_p; do ps -o pid=,command= -p "$st_q"; done
    pkill -9 -f -- "$D/" 2>/dev/null
    fail "$1 left processes running: $st_p"
  fi
}
cat_errs() {
  ce_bad=0
  for ce_f in $(find "$1" -name '*.err' -type f | sort); do
    echo "--- $ce_f"; cat "$ce_f"
    grep -q ThreadSanitizer "$ce_f" && { echo "FAIL $ce_f holds a ThreadSanitizer report"; ce_bad=1; }
  done
  return "$ce_bad"
}
snap() {
  ( cd "$1" && find . | sort && find . -type f -exec cksum {} + | sort )
}
# A build dir under $D/fake whose graphstore and graphstore_server link to
# the real ones and whose graphstore_loadgen is a script: run prints a run
# line with errors=1 and exits 1; writer prints a 'writer error' line on
# stderr and exits 1.
fake_build() {
  FB="$D/fake"
  mkdir -p "$FB/tools/cli" "$FB/tools/server" || fail "mkdir $FB"
  ln -s "$G" "$FB/tools/cli/graphstore" || fail "link graphstore"
  ln -s "$SV" "$FB/tools/server/graphstore_server" || fail "link graphstore_server"
  cat > "$FB/tools/server/graphstore_loadgen" <<'FAKE'
#!/bin/sh
case $1 in
  run) echo "run mode=read clients=1 requests=64 errors=1 elapsed_us=1 rps=64000000 min_ns=1 median_ns=1 p99_ns=1 max_ns=1"; exit 1 ;;
  writer) echo "writer error add-user k9 w0 n0 1990 10001: injected" >&2; exit 1 ;;
esac
exit 1
FAKE
  chmod +x "$FB/tools/server/graphstore_loadgen" || fail "chmod"
}
]=])

function(graphstore_server_m8_3_smoke name id script)
  graphstore_server_tools_test(${name} ${id}
    "${graphstore_server_smoke_prelude}${graphstore_server_m8_3_prelude}${script}"
    $<TARGET_FILE:graphstore_server>
    $<TARGET_FILE:graphstore_client>
    $<TARGET_FILE:graphstore>
    $<TARGET_FILE:graphstore_loadgen>
    ${CMAKE_BINARY_DIR})
endfunction()

# M-003-S1-gjiu normal: m8_suite.sh with --users 200 --friendships 600
# --seed 7 --requests 64 and client counts 1, 2 and 4 exits 0; m8-suite.txt
# holds the args line and one exit=0 step line per step; m8-server-load.txt
# holds the args, uname, Darwin machine, info, load and listening lines, six
# run lines with requests=64 errors=0 and min_ns <= median_ns <= p99_ns <=
# max_ns, one stopped line, the verify line and the stats lines, in order.
# With a loadgen whose run step reports errors=1 and exits 1, the suite
# writes that step's line, stops the server and exits 1.
graphstore_server_m8_3_smoke(M8_3S1_suiteTiny_M-003-S1-gjiu M-003-S1-gjiu [=[
W="$D/suite-work"; O="$D/suite-out"
mkdir -p "$W" "$O" || fail "mkdir"
FLAGS="--users 200 --friendships 600 --seed 7 --requests 64 --clients 1,2,4"
run_long 240 sh "$SUITE" "$B" "$W" "$O" $FLAGS
cat_errs "$W" || fail "m8_suite.sh server stderr"
strays "m8_suite.sh"
want_rc 0 "m8_suite.sh"
ST="$O/m8-suite.txt"; LD="$O/m8-server-load.txt"
[ -f "$ST" ] || fail "no $ST"
[ -f "$LD" ] || fail "no $LD"
echo "--- m8-suite.txt"; cat "$ST"
echo "--- m8-server-load.txt"; cat "$LD"
sed -n 1p "$ST" | grep -qE "^args .*$FLAGS\$" || fail "m8-suite.txt line 1 is not the args line"
{
  for s in generate load server-start run-read-1 run-read-2 run-read-4 \
    run-mixed-1 run-mixed-2 run-mixed-4 server-stop verify stats; do
    echo "step $s exit=0"
  done
} > "$D/steps.want"
sed 1d "$ST" > "$D/steps.got"
cmp -s "$D/steps.want" "$D/steps.got" || { diff "$D/steps.want" "$D/steps.got"; fail "m8-suite.txt step lines"; }
sed -n 1p "$LD" | grep -qE "^args .*$FLAGS\$" || fail "m8-server-load.txt line 1 is not the args line"
[ "$(sed -n 2p "$LD")" = "$(uname -srm)" ] || fail "m8-server-load.txt line 2 is not uname -srm"
# line N of the first line matching regex E, or 0
first() { fl=$(grep -n -E -- "$1" "$LD" | head -n 1 | cut -d: -f1); echo "${fl:-0}"; }
last() { ll=$(grep -n -E -- "$1" "$LD" | tail -n 1 | cut -d: -f1); echo "${ll:-0}"; }
count() { grep -c -E -- "$1" "$LD"; }
[ "$(count '^info (compiler|build_type|sanitizers|ndebug)=')" -eq 4 ] || fail "m8-server-load.txt holds not 4 info lines"
L_INFO=$(first '^info compiler=')
if [ "$(uname -s)" = Darwin ]; then
  for v in "$(sysctl -n hw.model)" "$(sysctl -n machdep.cpu.brand_string)" "$(sysctl -n hw.memsize)" \
    "$(sysctl -n hw.ncpu)" "$(sw_vers -productVersion)"; do
    lv=$(grep -n -x -F -- "$v" "$LD" | head -n 1 | cut -d: -f1)
    [ -n "$lv" ] && [ "$lv" -gt 2 ] && [ "$lv" -lt "$L_INFO" ] ||
      fail "m8-server-load.txt lacks the machine line '$v' between uname and the info lines"
  done
fi
[ "$(count '^load file=.* users=200 friendships=600 ')" -eq 1 ] || fail "m8-server-load.txt holds not 1 load line"
[ "$(count '^listening host=127\.0\.0\.1 port=[0-9]+ max_connections=64$')" -eq 1 ] || fail "m8-server-load.txt holds not 1 listening line"
RUNRE='^run mode=(read|mixed) clients=[0-9]+ requests=64 errors=0 elapsed_us=[0-9]+ rps=[0-9]+ min_ns=[0-9]+ median_ns=[0-9]+ p99_ns=[0-9]+ max_ns=[0-9]+$'
[ "$(count '^run ')" -eq 6 ] || fail "m8-server-load.txt holds not 6 run lines"
[ "$(count "$RUNRE")" -eq 6 ] || fail "m8-server-load.txt run lines are not all requests=64 errors=0"
for m in read mixed; do
  for c in 1 2 4; do
    [ "$(count "^run mode=$m clients=$c requests=64 errors=0 ")" -eq 1 ] || fail "m8-server-load.txt holds not 1 run line for mode=$m clients=$c"
  done
done
grep -E '^run ' "$LD" | sed -E 's/.* min_ns=([0-9]+) median_ns=([0-9]+) p99_ns=([0-9]+) max_ns=([0-9]+)$/\1 \2 \3 \4/' > "$D/ns.txt"
while read -r a b c d; do
  [ "$a" -le "$b" ] && [ "$b" -le "$c" ] && [ "$c" -le "$d" ] || fail "run line ns not ordered: $a $b $c $d"
done < "$D/ns.txt"
[ "$(count '^stopped connections=[0-9]+ requests=[0-9]+$')" -eq 1 ] || fail "m8-server-load.txt holds not 1 stopped line"
[ "$(count '^verify index=ok$')" -eq 1 ] || fail "m8-server-load.txt holds not 1 verify index=ok line"
[ "$(count '^stats users=[0-9]+ ')" -eq 1 ] || fail "m8-server-load.txt holds not 1 stats line"
[ "$(count '^open open_us=[0-9]+ ')" -eq 1 ] || fail "m8-server-load.txt holds not 1 open line"
prev=2
for p in "$L_INFO" "$(last '^info ndebug=')" "$(first '^load file=')" "$(first '^listening ')" \
  "$(first '^run ')" "$(last '^run ')" "$(first '^stopped ')" "$(first '^verify ')" \
  "$(first '^stats users=')" "$(first '^open open_us=')"; do
  [ "$p" -gt "$prev" ] || fail "m8-server-load.txt lines out of order at line $p after $prev"
  prev=$p
done
# A run step whose loadgen reports errors=1 and exits 1 ends the suite with
# that step's line and exit 1, and the server is stopped.
fake_build
W2="$D/fail-work"; O2="$D/fail-out"
mkdir -p "$W2" "$O2" || fail "mkdir"
run_long 240 sh "$SUITE" "$FB" "$W2" "$O2" --users 200 --friendships 600 --seed 7 --requests 64 --clients 1
cat_errs "$W2" || fail "m8_suite.sh server stderr with a failing run step"
strays "m8_suite.sh with a failing run step"
want_rc 1 "m8_suite.sh with a failing run step"
printf 'step generate exit=0\nstep load exit=0\nstep server-start exit=0\nstep run-read-1 exit=1\n' > "$D/fail-steps.want"
sed 1d "$O2/m8-suite.txt" > "$D/fail-steps.got"
cmp -s "$D/fail-steps.want" "$D/fail-steps.got" ||
  { diff "$D/fail-steps.want" "$D/fail-steps.got"; fail "m8-suite.txt step lines with a failing run step"; }
finish || exit 1
echo "M-003-S1-gjiu PASS"
]=])

# M-003-S2-gjiu normal: net_kill9_loop.sh with --rounds 3 --writers 2
# --users 200 --friendships 600 --seed 7 exits 0 with three round lines each
# holding missing=0 and index=ok and one SUMMARY line with missing=0 and
# acked_users above 0. With a writer that prints a 'writer error' line, a
# one-round loop prints that stderr and a FAIL round line and exits 1.
graphstore_server_m8_3_smoke(M8_3S2_netKill9Small_M-003-S2-gjiu M-003-S2-gjiu [=[
W="$D/loop-work"
mkdir -p "$W" || fail "mkdir"
run_long 240 sh "$LOOP" "$B" "$W" --rounds 3 --writers 2 --users 200 --friendships 600 --seed 7
cat_errs "$W" || fail "net_kill9_loop.sh server or writer stderr"
strays "net_kill9_loop.sh"
echo "--- net_kill9_loop.sh stdout"; cat "$D/out"
want_rc 0 "net_kill9_loop.sh"
[ "$(grep -c -E '^round ' "$D/out")" -eq 3 ] || fail "net_kill9_loop.sh printed not 3 round lines"
for r in 1 2 3; do
  grep -qE "^round $r/3 delay=0\.[2-9][0-9][0-9]s writers=2 acked_users=[0-9]+ acked_friendships=[0-9]+ missing=0 users=[0-9]+ index=ok\$" "$D/out" ||
    fail "round $r line"
done
[ "$(grep -c -E '^SUMMARY ' "$D/out")" -eq 1 ] || fail "net_kill9_loop.sh printed not 1 SUMMARY line"
grep -qE '^SUMMARY rounds=3 writers=2 acked_users=[1-9][0-9]* acked_friendships=[0-9]+ missing=0$' "$D/out" ||
  fail "SUMMARY line"
# A writer that prints a 'writer error' line fails its round: the loop prints
# that stderr and a FAIL round line and exits 1. The loop's output is checked
# without being printed, since its FAIL line would match the test's own
# failure regex.
fake_build
W2="$D/fail-work"
mkdir -p "$W2" || fail "mkdir"
run_long 240 sh "$LOOP" "$FB" "$W2" --rounds 1 --writers 1 --users 200 --friendships 600 --seed 7
grep -q ThreadSanitizer "$W2"/server-*.err 2>/dev/null && { cat "$W2"/server-*.err; fail "server stderr holds a ThreadSanitizer report"; }
strays "net_kill9_loop.sh with a writer error"
[ "$rc" -eq 1 ] || { cat "$D/err"; fail "net_kill9_loop.sh with a writer error: exit $rc, want 1"; }
cat "$D/out" "$D/err" | grep -q 'writer error add-user k9 w0 n0 1990 10001: injected' ||
  fail "net_kill9_loop.sh with a writer error does not print the writer stderr"
grep -q 'FAIL' "$D/out" || { cat "$D/err"; fail "net_kill9_loop.sh with a writer error prints no FAIL round line"; }
grep -q '^SUMMARY ' "$D/out" && fail "net_kill9_loop.sh with a writer error printed a SUMMARY line"
finish || exit 1
echo "M-003-S2-gjiu PASS"
]=])

# M-003-S3-gjiu edge: graphstore_loadgen run with --requests not a multiple
# of --clients, --clients 0, --clients 64 or a --mode other than read and
# mixed exits 2 with its usage line before connecting; --requests equal to
# --clients exits 0 with one run line of errors=0. The server's stopped line
# then counts only that run's connections and requests: one stats control
# connection and one connection per client, one request each.
graphstore_server_m8_3_smoke(M8_3S3_loadgenBounds_M-003-S3-gjiu M-003-S3-gjiu [=[
mkstore "$S"
start_server "$S" --port 0
for a in "--clients 2 --requests 3 --mode read" "--clients 0 --requests 4 --mode read" \
  "--clients 64 --requests 64 --mode read" "--clients 1 --requests 1 --mode write"; do
  run "$LG" run --port "$PORT" $a --seed 7; want_rc 2 "graphstore_loadgen run $a"
  grep -qE 'usage: .*graphstore_loadgen' "$D/err" || fail "graphstore_loadgen run $a: no usage line on stderr"
  [ ! -s "$D/out" ] || fail "graphstore_loadgen run $a printed stdout"
done
run "$LG" run --port "$PORT" --mode read --clients 4 --requests 4 --seed 7
want_rc 0 "graphstore_loadgen run --clients 4 --requests 4"
[ "$(grep -c . "$D/out")" -eq 1 ] || fail "graphstore_loadgen run printed not 1 line"
grep -qxE 'run mode=read clients=4 requests=4 errors=0 elapsed_us=[0-9]+ rps=[0-9]+ min_ns=[0-9]+ median_ns=[0-9]+ p99_ns=[0-9]+ max_ns=[0-9]+' "$D/out" ||
  fail "graphstore_loadgen run line"
stop_server TERM
grep -qxE 'stopped connections=5 requests=5' "$D/server-$SN.out" ||
  fail "stopped line does not count 5 connections and 5 requests: $(cat "$D/server-$SN.out")"
finish || exit 1
echo "M-003-S3-gjiu PASS"
]=])

# M-003-S4-gjiu edge: m8_suite.sh and net_kill9_loop.sh with a missing
# required flag or a non-empty workdir or outdir exit 2 with a usage or
# refusal line and leave every existing file in place.
graphstore_server_m8_3_smoke(M8_3S4_scriptsRefuse_M-003-S4-gjiu M-003-S4-gjiu [=[
T="$D/t"
mkdir -p "$T/full" "$T/empty" || fail "mkdir"
printf 'keep me\n' > "$T/full/keep.txt"
mkdir "$T/full/sub" && printf 'nested\n' > "$T/full/sub/also.txt" || fail "seed files"
snap "$T" > "$D/before.txt"
SF="--users 200 --friendships 600 --seed 7 --requests 64"
KF="--rounds 1 --writers 1 --users 200 --friendships 600"
check() {
  want_rc 2 "$1"
  cat "$D/out" "$D/err" | grep -q . || fail "$1: no usage or refusal line"
  snap "$T" > "$D/after.txt"
  cmp -s "$D/before.txt" "$D/after.txt" || { diff "$D/before.txt" "$D/after.txt"; fail "$1 changed files under $T"; }
}
run sh "$SUITE" "$B" "$T/w1" "$T/o1" $SF; check "m8_suite.sh without --clients"
run sh "$SUITE" "$B" "$T/full" "$T/empty" $SF --clients 1; check "m8_suite.sh with a non-empty workdir"
run sh "$SUITE" "$B" "$T/empty" "$T/full" $SF --clients 1; check "m8_suite.sh with a non-empty outdir"
run sh "$LOOP" "$B" "$T/w2" $KF; check "net_kill9_loop.sh without --seed"
run sh "$LOOP" "$B" "$T/full" $KF --seed 7; check "net_kill9_loop.sh with a non-empty workdir"
strays "the refused scripts"
finish || exit 1
echo "M-003-S4-gjiu PASS"
]=])

# M-003-S5-gjiu error: on a store loaded from tests/data/small_users.txt, an
# ack log built from the store's own users and friendships makes
# net_kill9_verify.sh print missing=0 and exit 0; that log with a line for
# user id <numUsers> appended, or with a friendship between two users that
# are not friends appended, or with user 0 acked under a name the store does
# not hold, makes it print missing=1 and exit 1.
graphstore_server_m8_3_smoke(M8_3S5_verifyCatchesLoss_M-003-S5-gjiu M-003-S5-gjiu [=[
mkstore "$S"
run "$G" stats "$S"; want_rc 0 "graphstore stats"
NU=$(sed -n 's/^stats users=\([0-9][0-9]*\) .*/\1/p' "$D/out")
[ -n "$NU" ] && [ "$NU" -ge 3 ] || fail "stats users"
GOOD="$D/acks-good.txt"; : > "$GOOD"
NF=0; NA=; NB=
i=0
while [ "$i" -lt "$NU" ]; do
  run "$G" user "$S" "$i"; want_rc 0 "graphstore user $i"
  name=$(sed -n 's/^user id=[0-9][0-9]* .* name=\(.*\)$/\1/p' "$D/out")
  [ -n "$name" ] || fail "graphstore user $i name"
  echo "user $i $name" >> "$GOOD"
  i=$((i + 1))
done
a=0
while [ "$a" -lt "$NU" ]; do
  run "$G" friends "$S" "$a"; want_rc 0 "graphstore friends $a"
  ids=$(sed -n 's/^friends id=[0-9][0-9]* .* ids=\([0-9,]*\)$/\1/p' "$D/out")
  for b in $(echo "$ids" | tr ',' ' '); do
    [ "$a" -lt "$b" ] && { echo "friend $a $b" >> "$GOOD"; NF=$((NF + 1)); }
  done
  if [ -z "$NA" ]; then
    b=$((a + 1))
    while [ "$b" -lt "$NU" ]; do
      case ",$ids," in *",$b,"*) ;; *) NA=$a; NB=$b; break ;; esac
      b=$((b + 1))
    done
  fi
  a=$((a + 1))
done
[ "$NF" -ge 1 ] || fail "the store holds no friendship"
[ -n "$NA" ] || fail "the store holds no pair of users that are not friends"
cat "$GOOD"
run sh "$VERIFY" "$G" "$S" "$GOOD"; want_rc 0 "net_kill9_verify.sh on the true ack log"
want_out "acked_users=$NU acked_friendships=$NF missing=0 users=$NU index=ok" "net_kill9_verify.sh on the true ack log"
cp "$GOOD" "$D/acks-user.txt"; echo "user $NU Nobody Here" >> "$D/acks-user.txt"
run sh "$VERIFY" "$G" "$S" "$D/acks-user.txt"; want_rc 1 "net_kill9_verify.sh with user $NU acked"
want_out "acked_users=$((NU + 1)) acked_friendships=$NF missing=1 users=$NU index=ok" "net_kill9_verify.sh with user $NU acked"
cp "$GOOD" "$D/acks-friend.txt"; echo "friend $NA $NB" >> "$D/acks-friend.txt"
run sh "$VERIFY" "$G" "$S" "$D/acks-friend.txt"; want_rc 1 "net_kill9_verify.sh with friendship $NA $NB acked"
want_out "acked_users=$NU acked_friendships=$((NF + 1)) missing=1 users=$NU index=ok" "net_kill9_verify.sh with friendship $NA $NB acked"
sed '1s/^user 0 .*/user 0 Not Stored/' "$GOOD" > "$D/acks-name.txt"
run sh "$VERIFY" "$G" "$S" "$D/acks-name.txt"; want_rc 1 "net_kill9_verify.sh with user 0 acked under another name"
want_out "acked_users=$NU acked_friendships=$NF missing=1 users=$NU index=ok" "net_kill9_verify.sh with user 0 acked under another name"
finish || exit 1
echo "M-003-S5-gjiu PASS"
]=])

# M-003-S6-gjiu error: graphstore_loadgen run and graphstore_loadgen writer to
# a port with no listener each exit 6 with one stderr line naming
# 127.0.0.1:<port>.
graphstore_server_m8_3_smoke(M8_3S6_loadgenNoServer_M-003-S6-gjiu M-003-S6-gjiu [=[
mkstore "$S"
start_server "$S" --port 0
FREE=$PORT
stop_server TERM
run "$LG" run --port "$FREE" --mode read --clients 1 --requests 1 --seed 7
want_rc 6 "graphstore_loadgen run to a port with no listener"
want_err "127.0.0.1:$FREE" "graphstore_loadgen run to a port with no listener"
[ "$(grep -c . "$D/err")" -eq 1 ] || fail "graphstore_loadgen run to a port with no listener prints not 1 stderr line"
run "$LG" writer --port "$FREE" --clients 1 --seed 7 --ack-log "$D/acks.txt"
want_rc 6 "graphstore_loadgen writer to a port with no listener"
want_err "127.0.0.1:$FREE" "graphstore_loadgen writer to a port with no listener"
[ "$(grep -c . "$D/err")" -eq 1 ] || fail "graphstore_loadgen writer to a port with no listener prints not 1 stderr line"
finish || exit 1
echo "M-003-S6-gjiu PASS"
]=])

# Documentation and raw-file checks for milestone 8. Each M8_4S<n> test runs
# server_docs_test.cmake for one scenario against the source tree, with its
# own work dir under this build dir.
function(graphstore_server_docs_test name scenario)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCENARIO=${scenario}
      -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/${name}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/server_docs_test.cmake
  )
endfunction()

# M-004-S1-gjiu normal: docs/measurements.md names m8-suite.txt,
# m8-server-load.txt and m8-kill9-net.txt; each raw file's first line is
# 'args ' plus the documented command; m8-server-load.txt holds ten run lines
# with requests=20000 errors=0 and info build_type=Release sanitizers=none
# ndebug=yes; m8-suite.txt holds every step with exit=0; m8-kill9-net.txt
# holds 100 round lines and a SUMMARY line with rounds=100 and missing=0; no
# m8 raw file holds an absolute path, a home-dir path or the proofs path.
graphstore_server_docs_test(M8_4S1_rawFilesHoldTheRuns_M-004-S1-gjiu S1)

# M-004-S2-gjiu normal: every multi-digit number in the milestone 8 sections
# of docs/measurements.md is a whole number in a named m8 raw file, and each
# of the 37 rows of '## Summary, milestone 8' equals the field on the one raw
# line with its prefix.
graphstore_server_docs_test(M8_4S2_m8SectionsTraceToRaw_M-004-S2-gjiu S2)

# M-004-S3-gjiu edge: README '## Server', Roadmap item 8, Layout, Limits and
# More; docs/study-guide/07-server.md title and h3 headings as part 6;
# tools/bench/README.md '## Layout for M8' names tools/server.
graphstore_server_docs_test(M8_4S3_readmeServerDocs_M-004-S3-gjiu S3)

# M-004-S4-gjiu error: on a copy of the docs with one m8 number changed and
# one Summary value replaced, the trace and Summary checks report exactly
# that number and that row.
graphstore_server_docs_test(M8_4S4_checkerReportsDoctored_M-004-S4-gjiu S4)

# M-004-S5-gjiu keep: docs/measurements.md begins with the bytes of main
# 953169f (61970 bytes, SHA-256 below, through '## Summary, milestone 7'),
# whatever follows them starts a new '## ' section, and every pre-existing
# docs ctest directory passes. RUN_SERIAL keeps the nested ctest runs from
# sharing work dirs with a parallel run of the same tests.
add_test(NAME M8_4S5_lockedDocsKeepPassing_M-004-S5-gjiu
  COMMAND sh -c [=[
ctest=$1; B=$2; D=$3; S=$4; cmake=$5
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
sha() { "$cmake" -E sha256sum "$1" | cut -d' ' -f1; }
head -c 61970 "$S/docs/measurements.md" > "$D/m7-prefix.md"
[ "$(sha "$D/m7-prefix.md")" = f5d0e4831406c121f6f69dd6ce1be2f291f2593b6ef23d5cef9326d8695696d5 ] ||
  echo "FAIL docs/measurements.md does not begin with its main 953169f bytes through the milestone 7 Summary"
tail -c +61971 "$S/docs/measurements.md" > "$D/rest.md"
if [ -s "$D/rest.md" ]; then
  first=$(grep -v -m 1 '^$' "$D/rest.md")
  case $first in
    '## '*) ;;
    *) echo "FAIL text after the milestone 7 Summary does not start a new section: $first" ;;
  esac
fi
for dir in docs docs_wal docs_index docs_concurrency docs_measure docs_final docs_readme docs_m7 bench_m7; do
  "$ctest" --test-dir "$B/tests/$dir" --no-tests=error --output-on-failure > "$D/run.txt" 2>&1
  rc=$?
  sed 's/FAIL/F_AIL/g' "$D/run.txt"
  [ "$rc" -eq 0 ] || echo "FAIL ctest tests/$dir exit $rc"
  grep -qE '^100% tests passed' "$D/run.txt" || echo "FAIL ctest tests/$dir did not pass every test"
done
echo "M-004-S5-gjiu done"
]=] sh
    ${CMAKE_CTEST_COMMAND}
    ${CMAKE_BINARY_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/M8_4S5_lockedDocsKeepPassing_M-004-S5-gjiu
    ${PROJECT_SOURCE_DIR}
    ${CMAKE_COMMAND}
)
set_tests_properties(M8_4S5_lockedDocsKeepPassing_M-004-S5-gjiu PROPERTIES
  TIMEOUT 1800
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M-004-S5-gjiu done"
  FAIL_REGULAR_EXPRESSION "FAIL")
