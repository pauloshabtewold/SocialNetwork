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
