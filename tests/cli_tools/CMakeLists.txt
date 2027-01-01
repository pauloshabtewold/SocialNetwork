include(GoogleTest)

# In-process tests of the graphstore commands against the Network methods.
add_executable(graphstore_cli_tests cli_commands_test.cpp cli_property_test.cpp)
target_link_libraries(graphstore_cli_tests PRIVATE graphstore_cli_core GTest::gtest_main)
# bench_data.h gives the makeUsers and randomPairs rows generate is checked
# against; its inline printInfo reads the two build definitions.
string(REPLACE ";" "," graphstore_cli_tests_sanitize "${GRAPHSTORE_SANITIZE}")
target_include_directories(graphstore_cli_tests PRIVATE ${PROJECT_SOURCE_DIR}/tools/lookup)
target_compile_definitions(graphstore_cli_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data"
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_cli_tests_sanitize}"
)
graphstore_target_warnings(graphstore_cli_tests)
gtest_discover_tests(graphstore_cli_tests)

# The built graphstore program on store paths that do not exist: only load
# creates a store, and a refused load removes the files it created.
add_executable(graphstore_cli_missing_store_tests cli_missing_store_test.cpp)
target_link_libraries(graphstore_cli_missing_store_tests PRIVATE graphstore_cli_core GTest::gtest_main)
add_dependencies(graphstore_cli_missing_store_tests graphstore)
target_compile_definitions(graphstore_cli_missing_store_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data"
  GRAPHSTORE_CLI_PROGRAM="$<TARGET_FILE:graphstore>"
)
graphstore_target_warnings(graphstore_cli_missing_store_tests)
gtest_discover_tests(graphstore_cli_missing_store_tests)

# Real-program smokes for the graphstore tool. Each test runs
# sh -c '<script>' sh G D R [extra] with G the graphstore binary, D the test's
# own work dir under this build dir (removed and recreated first) and R the
# repo root. A passing script ends with a '<id> PASS' line; a failed check
# prints a line starting with FAIL.
function(graphstore_cli_tools_test name id script)
  add_test(NAME ${name}
    COMMAND sh -c "${graphstore_cli_prelude}${script}" sh
      $<TARGET_FILE:graphstore>
      ${CMAKE_CURRENT_BINARY_DIR}/${name}
      ${PROJECT_SOURCE_DIR}
      ${ARGN}
  )
  set_tests_properties(${name} PROPERTIES
    TIMEOUT 300
    PASS_REGULAR_EXPRESSION "${id} PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endfunction()

# Shared shell helpers, prepended by graphstore_cli_tools_test to every smoke
# script. gs runs graphstore
# with stdout and stderr in files and sets rc; mask replaces the timing values
# with T; snap prints a checksum of every store file but the lock file.
set(graphstore_cli_prelude [=[
G=$1; D=$2; R=$3
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
S="$D/store.gsdb"
gs() { "$G" "$@" > "$D/out" 2> "$D/err"; rc=$?; }
show() { echo "--- stdout"; cat "$D/out"; echo "--- stderr"; cat "$D/err"; }
mask() { sed -E 's/(read_us|store_us|lookup_ns|open_us)=[0-9]+/\1=T/g' "$D/out"; }
want_rc() { [ "$rc" -eq "$1" ] || { echo "FAIL $2: exit $rc, want $1"; show; exit 1; }; }
want_out() {
  got=$(mask)
  [ "$got" = "$1" ] || { echo "FAIL $2: stdout '$got', want '$1'"; show; exit 1; }
}
want_err() {
  grep -q -F -- "$1" "$D/err" || { echo "FAIL $2: stderr lacks '$1'"; show; exit 1; }
}
snap() {
  for f in "$S" "$S".*; do
    case "$f" in *.lock) continue ;; esac
    [ -f "$f" ] && printf '%s %s\n' "${f##*/}" "$(cksum < "$f")"
  done
}
]=])

# M-001-S1-nqlr: one-shot load, path, distance, groups, suggest, friends, user
# (index and scan), stats, verify and checkpoint on tests/data/small_users.txt
# print the Network answers; generate with seed 7 is repeatable and loads into
# the rows and friendships it reports; each command exits 0.
graphstore_cli_tools_test(M_001_S1_sxcl_oneShotCommands M-001-S1-nqlr [=[
F="$R/tests/data/small_users.txt"
gs load "$S" "$F"; want_rc 0 load
want_out "load file=$F users=9 friendships=7 friend_records=14 read_us=T store_us=T" load
gs path "$S" 0 5; want_rc 0 "path 0 5"
want_out "path from=0 to=5 hops=3 ids=0,2,4,5" "path 0 5"
gs path "$S" 6 7; want_rc 0 "path 6 7"
want_out "path from=6 to=7 hops=1 ids=6,7" "path 6 7"
gs path "$S" 0 6; want_rc 0 "path 0 6"
want_out "path from=0 to=6 hops=none ids=none" "path 0 6"
gs distance "$S" 0 3; want_rc 0 "distance 0 3"
want_out "distance from=0 distance=3 to=5 ids=0,2,4,5" "distance 0 3"
gs distance "$S" 0 4; want_rc 0 "distance 0 4"
want_out "distance from=0 distance=4 to=none ids=none" "distance 0 4"
gs groups "$S"; want_rc 0 groups
want_out "groups count=3 largest=6" groups
gs groups "$S" --list; want_rc 0 "groups --list"
[ "$(sed -n 1p "$D/out")" = "groups count=3 largest=6" ] || { echo "FAIL groups --list first line"; show; exit 1; }
sets=$(sed -n '2,$p' "$D/out" | while IFS= read -r l; do
  size=$(printf '%s\n' "$l" | sed -n 's/^group size=\([0-9]*\) ids=.*$/\1/p')
  ids=$(printf '%s\n' "$l" | sed -n 's/^group size=[0-9]* ids=\(.*\)$/\1/p' | tr ',' '\n' | sort -n | paste -s -d, -)
  echo "$size $ids"
done | sort)
[ "$sets" = "1 8
2 6,7
6 0,1,2,3,4,5" ] || { echo "FAIL groups --list groups: $sets"; show; exit 1; }
gs suggest "$S" 0; want_rc 0 "suggest 0"
want_out "suggest who=0 score=2 ids=3" "suggest 0"
gs suggest "$S" 5; want_rc 0 "suggest 5"
want_out "suggest who=5 score=1 ids=2" "suggest 5"
gs suggest "$S" 8; want_rc 0 "suggest 8"
want_out "suggest who=8 score=0 ids=none" "suggest 8"
gs friends "$S" 2; want_rc 0 "friends 2"
want_out "friends id=2 path=index count=3 ids=0,3,4" "friends 2"
gs friends "$S" 2 --scan; want_rc 0 "friends 2 --scan"
want_out "friends id=2 path=scan count=3 ids=0,3,4" "friends 2 --scan"
gs friends "$S" 8; want_rc 0 "friends 8"
want_out "friends id=8 path=index count=0 ids=none" "friends 8"
gs user "$S" 2; want_rc 0 "user 2"
want_out "user id=2 path=index lookup_ns=T birth_year=1992 zip=60614 friends=3 name=Cora Vint" "user 2"
gs user "$S" 2 --scan; want_rc 0 "user 2 --scan"
want_out "user id=2 path=scan lookup_ns=T birth_year=1992 zip=60614 friends=3 name=Cora Vint" "user 2 --scan"
gs stats "$S"; want_rc 0 stats
dp=$(( $(wc -c < "$S") / 4096 )); ip=$(( $(wc -c < "$S.idx") / 4096 ))
[ "$(sed -n 1p "$D/out")" = "stats users=9 friend_records=14 data_pages=$dp index_pages=$ip" ] ||
  { echo "FAIL stats line"; show; exit 1; }
sed -n 2p "$D/out" | grep -qxE 'open open_us=[0-9]+ records_replayed=[0-9]+ images_applied=[0-9]+ pages_repaired=[0-9]+ torn_bytes_cut=[0-9]+ index_rebuilt=[01]' ||
  { echo "FAIL open line"; show; exit 1; }
[ "$(grep -c . "$D/out")" -eq 2 ] || { echo "FAIL stats prints 2 lines"; show; exit 1; }
gs verify "$S"; want_rc 0 verify
want_out "verify index=ok" verify
gs checkpoint "$S"; want_rc 0 checkpoint
want_out "checkpoint ok" checkpoint
gs generate "$D/gen7.txt" --users 20 --friendships 30 --seed 7; want_rc 0 generate
want_out "generated file=$D/gen7.txt users=20 friendships=30 friend_records=60 seed=7" generate
gs generate "$D/gen7b.txt" --seed 7 --friendships 30 --users 20; want_rc 0 "generate reordered flags"
want_out "generated file=$D/gen7b.txt users=20 friendships=30 friend_records=60 seed=7" "generate reordered flags"
cmp -s "$D/gen7.txt" "$D/gen7b.txt" || { echo "FAIL generate with seed 7 is not repeatable"; exit 1; }
gs load "$D/g.gsdb" "$D/gen7.txt"; want_rc 0 "load generated"
want_out "load file=$D/gen7.txt users=20 friendships=30 friend_records=60 read_us=T store_us=T" "load generated"
echo "M-001-S1-nqlr PASS"
]=])

# M-001-S2-nqlr: a shell fed on stdin adds a user and a friendship, answers
# path, quits with exit 0, and a later one-shot stats sees the changes with no
# lock error.
graphstore_cli_tools_test(M_001_S2_sxcl_shellSession M-001-S2-nqlr [=[
gs load "$S" "$R/tests/data/small_users.txt"; want_rc 0 load
printf 'add-user Zed Quill 1990 90210\nadd-friend 9 8\npath 9 8\npath 0 9\nquit\n' > "$D/in.txt"
"$G" shell "$S" < "$D/in.txt" > "$D/out" 2> "$D/err"; rc=$?
want_rc 0 shell
want_out "added user id=9
added friendship a=9 b=8
path from=9 to=8 hops=1 ids=9,8
path from=0 to=9 hops=none ids=none" shell
[ ! -s "$D/err" ] || { echo "FAIL shell stderr not empty"; show; exit 1; }
gs stats "$S"; want_rc 0 "stats after shell"
sed -n 1p "$D/out" | grep -qE '^stats users=10 friend_records=16 ' || { echo "FAIL stats after shell"; show; exit 1; }
if grep -q 'another handle or process' "$D/err"; then echo "FAIL store still locked"; show; exit 1; fi
gs user "$S" 9; want_rc 0 "user 9"
want_out "user id=9 path=index lookup_ns=T birth_year=1990 zip=90210 friends=1 name=Zed Quill" "user 9"
echo "M-001-S2-nqlr PASS"
]=])

# M-001-S3-nqlr: the shell skips blank and # lines, keeps going after failed
# commands, and at end of input without quit exits 1 with every later command
# answered and the store closed; a failed command then quit exits 1 too.
graphstore_cli_tools_test(M_001_S3_sxcl_shellKeepsGoing M-001-S3-nqlr [=[
gs load "$S" "$R/tests/data/small_users.txt"; want_rc 0 load
printf '\n# a comment\n \t \npath 0 5\nfrobnicate 1 2\npath 0 x\nadd-user Yan Ott 2000 12345\npath 0 1\n' > "$D/in.txt"
"$G" shell "$S" < "$D/in.txt" > "$D/out" 2> "$D/err"; rc=$?
want_rc 1 "shell with failures"
want_out "path from=0 to=5 hops=3 ids=0,2,4,5
added user id=9
path from=0 to=1 hops=1 ids=0,1" "shell with failures"
grep -q '^error frobnicate: ' "$D/err" || { echo "FAIL no error frobnicate line"; show; exit 1; }
grep -q '^error path: ' "$D/err" || { echo "FAIL no error path line"; show; exit 1; }
[ "$(grep -vc '^error ' "$D/err")" -eq 0 ] || { echo "FAIL stderr line without error prefix"; show; exit 1; }
gs stats "$S"; want_rc 0 "stats after shell"
sed -n 1p "$D/out" | grep -qE '^stats users=10 friend_records=14 ' || { echo "FAIL stats after shell"; show; exit 1; }
printf 'path 0 99\nquit\n' > "$D/in2.txt"
"$G" shell "$S" < "$D/in2.txt" > "$D/out" 2> "$D/err"; rc=$?
want_rc 1 "failed command then quit"
want_err "error path: unknown user 99" "failed command then quit"
gs stats "$S"; want_rc 0 "stats after second shell"
echo "M-001-S3-nqlr PASS"
]=])

# M-001-S4-nqlr: a shell killed with kill -9 after it printed 8 added lines
# keeps every added user and friendship on reopen and verify prints index=ok.
# The smoke polls once a second for at most 120 polls (design default
# PD-019) and prints FAIL with the shell output on timeout.
graphstore_cli_tools_test(M_001_S4_sxcl_shellKill9 M-001-S4-nqlr [=[
trap '' PIPE
printf '0\n' > "$D/empty_users.txt"
gs load "$S" "$D/empty_users.txt"; want_rc 0 "load empty users file"
mkfifo "$D/in" || { echo "FAIL mkfifo"; exit 1; }
"$G" shell "$S" < "$D/in" > "$D/out" 2> "$D/err" &
pid=$!
exec 3> "$D/in"
printf 'add-user Kay Zero 1990 10000\nadd-user Kay One 1991 10001\nadd-user Kay Two 1992 10002\nadd-user Kay Three 1993 10003\nadd-user Kay Four 1994 10004\nadd-friend 0 1\nadd-friend 1 2\nadd-friend 3 4\n' >&3
i=0; n=0
while [ "$i" -lt 120 ]; do
  n=$(grep -c '^added ' "$D/out")
  [ "$n" -ge 8 ] && break
  kill -0 "$pid" 2> /dev/null || { echo "FAIL shell exited before 8 added lines ($n)"; show; exec 3>&-; exit 1; }
  sleep 1
  i=$((i + 1))
done
if [ "$n" -lt 8 ]; then
  echo "FAIL $n of 8 added lines after 120 polls"
  show
  kill -9 "$pid" 2> /dev/null
  exec 3>&-
  exit 1
fi
kill -9 "$pid"
wait "$pid"; st=$?
exec 3>&-
[ "$st" -eq 137 ] || { echo "FAIL shell wait status $st, want 137"; show; exit 1; }
want_out "added user id=0
added user id=1
added user id=2
added user id=3
added user id=4
added friendship a=0 b=1
added friendship a=1 b=2
added friendship a=3 b=4" "added lines before kill"
gs stats "$S"; want_rc 0 "stats after kill"
sed -n 1p "$D/out" | grep -qE '^stats users=5 friend_records=6 ' || { echo "FAIL stats after kill"; show; exit 1; }
gs friends "$S" 1; want_rc 0 "friends 1"
want_out "friends id=1 path=index count=2 ids=0,2" "friends 1"
gs user "$S" 4; want_rc 0 "user 4"
want_out "user id=4 path=index lookup_ns=T birth_year=1994 zip=10004 friends=1 name=Kay Four" "user 4"
gs verify "$S"; want_rc 0 verify
want_out "verify index=ok" verify
echo "M-001-S4-nqlr PASS"
]=])

# M-001-S5-nqlr: load onto a store holding users without --replace exits 2
# naming the store and its user count with the store files unchanged, and
# load --replace replaces it; generate onto an existing file exits 2 with the
# file unchanged; generate --users 0 or friendships above users*(users-1)/2
# exits 2 naming the flag and writes no file.
graphstore_cli_tools_test(M_001_S5_sxcl_loadAndGenerateRefusals M-001-S5-nqlr [=[
gs load "$S" "$R/tests/data/small_users.txt"; want_rc 0 load
gs stats "$S"; want_rc 0 "baseline stats"
before=$(snap)
gs load "$S" "$R/tests/data/small_users.txt"; want_rc 2 "load without --replace"
want_err "$S" "load without --replace"
want_err "9 users" "load without --replace"
[ "$(snap)" = "$before" ] || { echo "FAIL load without --replace changed the store files"; exit 1; }
gs generate "$D/five.txt" --users 5 --friendships 4 --seed 3; want_rc 0 "generate five"
gs load "$S" "$D/five.txt" --replace; want_rc 0 "load --replace"
want_out "load file=$D/five.txt users=5 friendships=4 friend_records=8 read_us=T store_us=T" "load --replace"
gs stats "$S"; want_rc 0 "stats after replace"
sed -n 1p "$D/out" | grep -qE '^stats users=5 friend_records=8 ' || { echo "FAIL stats after replace"; show; exit 1; }
sum=$(cksum < "$D/five.txt")
gs generate "$D/five.txt" --users 7 --friendships 3 --seed 9; want_rc 2 "generate onto existing file"
want_err "$D/five.txt" "generate onto existing file"
[ "$(cksum < "$D/five.txt")" = "$sum" ] || { echo "FAIL generate changed the existing file"; exit 1; }
gs generate "$D/zero.txt" --users 0 --friendships 0 --seed 1; want_rc 2 "generate --users 0"
want_err "--users" "generate --users 0"
[ ! -e "$D/zero.txt" ] || { echo "FAIL generate --users 0 wrote a file"; exit 1; }
gs generate "$D/over.txt" --users 4 --friendships 7 --seed 1; want_rc 2 "generate friendships above 6"
want_err "--friendships" "generate friendships above 6"
[ ! -e "$D/over.txt" ] || { echo "FAIL generate above the pair count wrote a file"; exit 1; }
gs generate "$D/full.txt" --users 4 --friendships 6 --seed 1; want_rc 0 "generate every pair"
want_out "generated file=$D/full.txt users=4 friendships=6 friend_records=12 seed=1" "generate every pair"
echo "M-001-S5-nqlr PASS"
]=])

# M-001-S6-nqlr: an unknown command, a missing argument, a non-numeric id, an
# id equal to numUsers or add-user with an empty name exits 2 with a usage or
# unknown user line; add-friend a a, a duplicate add-friend and remove-friend
# of a non-friendship exit 4 with the store's message (PD-020); the store is
# unchanged throughout.
graphstore_cli_tools_test(M_001_S6_sxcl_badArguments M-001-S6-nqlr [=[
gs load "$S" "$R/tests/data/small_users.txt"; want_rc 0 load
gs stats "$S"; want_rc 0 "baseline stats"
before=$(snap)
gs; want_rc 2 "no arguments"
want_err usage "no arguments"
gs frobnicate "$S"; want_rc 2 "unknown command"
want_err usage "unknown command"
gs path "$S" 0; want_rc 2 "path missing argument"
[ -s "$D/err" ] || { echo "FAIL path missing argument: empty stderr"; exit 1; }
gs path "$S" 0 x; want_rc 2 "path non-numeric"
[ -s "$D/err" ] || { echo "FAIL path non-numeric: empty stderr"; exit 1; }
gs user "$S" 9; want_rc 2 "user 9"
want_err "unknown user 9" "user 9"
gs add-friend "$S" 0 9; want_rc 2 "add-friend 0 9"
want_err "unknown user 9" "add-friend 0 9"
gs add-user "$S" 1990 90210; want_rc 2 "add-user empty name"
[ -s "$D/err" ] || { echo "FAIL add-user empty name: empty stderr"; exit 1; }
[ "$(snap)" = "$before" ] || { echo "FAIL a usage error changed the store files"; exit 1; }
gs add-friend "$S" 0 0; want_rc 4 "add-friend 0 0"
want_err "$S: user 0 cannot befriend itself" "add-friend 0 0"
gs add-friend "$S" 0 1; want_rc 4 "duplicate add-friend"
want_err "$S: friendship 0-1 already exists" "duplicate add-friend"
gs remove-friend "$S" 0 3; want_rc 4 "remove-friend non-friends"
want_err "$S: friendship 0-3 does not exist" "remove-friend non-friends"
gs stats "$S"; want_rc 0 "stats after refusals"
sed -n 1p "$D/out" | grep -qE '^stats users=9 friend_records=14 ' || { echo "FAIL stats after refusals"; show; exit 1; }
gs friends "$S" 0; want_rc 0 "friends 0"
want_out "friends id=0 path=index count=2 ids=1,2" "friends 0"
echo "M-001-S6-nqlr PASS"
]=])

# M-001-S7-nqlr: load of a file readUsers rejects or a missing file exits 3
# with each diag line and the store unchanged; a second graphstore on a store
# a running shell holds exits 4 naming the store path.
graphstore_cli_tools_test(M_001_S7_sxcl_inputAndStoreErrors M-001-S7-nqlr [=[
gs load "$S" "$R/tests/data/small_users.txt"; want_rc 0 load
gs stats "$S"; want_rc 0 "baseline stats"
before=$(snap)
B="$R/tests/data/defects/bad_id_users.txt"
gs load "$S" "$B" --replace; want_rc 3 "load bad_id_users.txt"
want_err "$B:12: user id 7 does not match position 2" "load bad_id_users.txt"
F="$R/tests/data/defects/dangling_friend_users.txt"
gs load "$S" "$F" --replace; want_rc 3 "load dangling_friend_users.txt"
want_err "$F:6: unknown friend id" "load dangling_friend_users.txt"
M="$D/no_such_users.txt"
gs load "$S" "$M" --replace; want_rc 3 "load missing file"
want_err "$M: cannot open file" "load missing file"
[ "$(snap)" = "$before" ] || { echo "FAIL a rejected load changed the store files"; exit 1; }
trap '' PIPE
mkfifo "$D/in" || { echo "FAIL mkfifo"; exit 1; }
"$G" shell "$S" < "$D/in" > "$D/shell.out" 2> "$D/shell.err" &
pid=$!
exec 3> "$D/in"
printf 'path 0 1\n' >&3
i=0
while [ "$i" -lt 120 ]; do
  grep -q '^path from=0 to=1 ' "$D/shell.out" && break
  kill -0 "$pid" 2> /dev/null || { echo "FAIL holding shell exited"; cat "$D/shell.out" "$D/shell.err"; exec 3>&-; exit 1; }
  sleep 1
  i=$((i + 1))
done
grep -q '^path from=0 to=1 ' "$D/shell.out" ||
  { echo "FAIL holding shell gave no answer after 120 polls"; cat "$D/shell.out" "$D/shell.err"; kill -9 "$pid"; exec 3>&-; exit 1; }
gs stats "$S"; lrc=$rc; cp "$D/err" "$D/locked.err"
printf 'quit\n' >&3
exec 3>&-
wait "$pid"; st=$?
rc=$lrc; cp "$D/locked.err" "$D/err"; : > "$D/out"
want_rc 4 "second graphstore on a held store"
want_err "$S: the store is open in another handle or process" "second graphstore on a held store"
[ "$st" -eq 0 ] || { echo "FAIL holding shell exit $st"; cat "$D/shell.out" "$D/shell.err"; exit 1; }
gs stats "$S"; want_rc 0 "stats after the shell quit"
echo "M-001-S7-nqlr PASS"
]=])

# M-001-S9-nqlr (keep): every angle include under tools/cli is a standard
# header or an OS header on the check_std_only.sh allow-list, sh
# tools/ci/check_std_only.sh src passes, and the src lock tests pass.
graphstore_cli_tools_test(M_001_S9_sxcl_stdOnlyAndSrcLocks M-001-S9-nqlr [=[
C=$4; B=$5
cd "$R" || { echo "FAIL cd $R"; exit 1; }
mkdir -p "$D/angle" || { echo "FAIL mkdir"; exit 1; }
count=0
for f in tools/cli/*.h tools/cli/*.cpp; do
  [ -f "$f" ] || continue
  grep '^[[:space:]]*#[[:space:]]*include[[:space:]]*<' "$f" > "$D/angle/${f##*/}"
  count=$((count + 1))
done
[ "$count" -ge 3 ] || { echo "FAIL tools/cli holds $count source files"; exit 1; }
sh tools/ci/check_std_only.sh "$D/angle" || { echo "FAIL tools/cli angle include outside the allow-list"; exit 1; }
sh tools/ci/check_std_only.sh src || { echo "FAIL check_std_only.sh src"; exit 1; }
"$C" --test-dir "$B" -R '^(M_003_S4_rzxd_graphSourcesUnchanged|IndexStore[.]M_002_S14_jjoa_bplx_lockedStorageSuitesUnchanged)$' --no-tests=error --output-on-failure > "$D/locks.txt" 2>&1
lrc=$?
cat "$D/locks.txt"
[ "$lrc" -eq 0 ] || { echo "FAIL src lock tests exit $lrc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 2$' "$D/locks.txt" || { echo "FAIL not 2 of 2 src lock tests passed"; exit 1; }
echo "M-001-S9-nqlr PASS"
]=] ${CMAKE_CTEST_COMMAND} ${CMAKE_BINARY_DIR})
# RUN_SERIAL keeps the nested src lock ctest from sharing work dirs with a
# parallel run of the same tests (or with M_001_S11_gjiu's nested run of this
# test) under ctest -j.
set_tests_properties(M_001_S9_sxcl_stdOnlyAndSrcLocks PROPERTIES RUN_SERIAL TRUE)
