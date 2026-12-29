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
