include(GoogleTest)

# M12 server token authentication and opt-in TLS. ctest names carry the M12_
# prefix; the TLS tests, built only with -DGRAPHSTORE_TLS=ON, carry M12_TLS_.
# The gtests drive the real programs, whose paths reach them as compile
# definitions; tokens and certificates are made per test in a temp dir.
set(m12_program_definitions
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data"
  GRAPHSTORE_M12_SERVER="$<TARGET_FILE:graphstore_server>"
  GRAPHSTORE_M12_CLIENT="$<TARGET_FILE:graphstore_client>"
  GRAPHSTORE_M12_CLI="$<TARGET_FILE:graphstore>")

# AuthToken: tokensEqual, loadTokenFile and the auth exchange over plain TCP.
add_executable(m12_auth_tests auth_token_test.cpp m12_support.h)
target_link_libraries(m12_auth_tests PRIVATE graphstore_server_core GTest::gtest_main)
target_compile_definitions(m12_auth_tests PRIVATE ${m12_program_definitions})
add_dependencies(m12_auth_tests graphstore_server graphstore_client graphstore)
graphstore_target_warnings(m12_auth_tests)
gtest_discover_tests(m12_auth_tests TEST_PREFIX M12_ DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)

# M-004-S6-dpvz error: graphstore_server and graphstore_client with
# --token-file and no TLS and no --allow-plaintext-auth each exit 2 with the
# plaintext refusal line (naming --allow-plaintext-auth, not the usage line)
# and the server prints no listening line. The client dials port 1, where
# nothing listens, so a client that connected first would exit 6. Each run is
# killed by its PID after 20 s. The token never reaches the test output.
add_test(NAME M12_plaintextRefused_M-004-S6-dpvz
  COMMAND sh -c [=[
SV=$1; CL=$2; G=$3; D=$4; R=$5
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
S="$D/store.gsdb"
"$G" load "$S" "$R/tests/data/small_users.txt" > "$D/load.out" 2> "$D/load.err" < /dev/null ||
  { cat "$D/load.err"; echo "FAIL load"; exit 1; }
( umask 077; od -An -tx1 -N16 /dev/urandom | tr -d ' \n' > "$D/t.token" ) || { echo "FAIL token"; exit 1; }
TOK=$(cat "$D/t.token")
[ "${#TOK}" -eq 32 ] || { echo "FAIL token is not 32 hex characters"; exit 1; }
show() { sed -e "s/$TOK/<token>/g" -e 's/FAIL/F_AIL/g' "$@"; }
# bounded <name> <program> <args...>: runs it with no stdin, rc in $rc
bounded() {
  n=$1; shift
  "$@" > "$D/$n.out" 2> "$D/$n.err" < /dev/null &
  pid=$!
  i=0
  while kill -0 "$pid" 2> /dev/null && [ "$i" -lt 20 ]; do sleep 1; i=$((i + 1)); done
  if kill -0 "$pid" 2> /dev/null; then
    kill -9 "$pid"; wait "$pid"
    echo "--- $n stdout"; show "$D/$n.out"; echo "--- $n stderr"; show "$D/$n.err"
    echo "FAIL $n still ran after 20 s"; exit 1
  fi
  wait "$pid"; rc=$?
  echo "--- $n stdout"; show "$D/$n.out"; echo "--- $n stderr"; show "$D/$n.err"
}
refused() {
  n=$1
  [ "$rc" -eq 2 ] || { echo "FAIL $n exit $rc, want 2"; exit 1; }
  grep -q -e '^usage:' "$D/$n.err" && { echo "FAIL $n stderr is the usage line, not the plaintext refusal"; exit 1; }
  grep -q -F -e '--allow-plaintext-auth' "$D/$n.err" || { echo "FAIL $n stderr does not name --allow-plaintext-auth"; exit 1; }
  grep -q -F -e "$TOK" "$D/$n.out" "$D/$n.err" && { echo "FAIL $n output holds the token"; exit 1; }
  return 0
}
bounded server "$SV" "$S" --port 0 --token-file "$D/t.token"
refused server
grep -q '^listening ' "$D/server.out" && { echo "FAIL the server bound and listened"; exit 1; }
bounded client "$CL" --port 1 --token-file "$D/t.token" stats
refused client
rm -f -- "$D/t.token"
echo "M-004-S6-dpvz PASS"
]=] sh $<TARGET_FILE:graphstore_server> $<TARGET_FILE:graphstore_client> $<TARGET_FILE:graphstore>
    ${CMAKE_CURRENT_BINARY_DIR}/M12_plaintextRefused ${PROJECT_SOURCE_DIR}
)
set_tests_properties(M12_plaintextRefused_M-004-S6-dpvz PROPERTIES
  TIMEOUT 120
  PASS_REGULAR_EXPRESSION "M-004-S6-dpvz PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# M-004-S7-dpvz error (default build part): graphstore_server --tls-cert and
# --tls-key in a build without GRAPHSTORE_TLS exits 2 with
# 'built without TLS (configure with -DGRAPHSTORE_TLS=ON)' and prints no
# listening line.
if(NOT GRAPHSTORE_TLS)
  add_test(NAME M12_builtWithoutTls_M-004-S7-dpvz
    COMMAND sh -c [=[
SV=$1; G=$2; D=$3; R=$4
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
S="$D/store.gsdb"
"$G" load "$S" "$R/tests/data/small_users.txt" > "$D/load.out" 2> "$D/load.err" < /dev/null ||
  { cat "$D/load.err"; echo "FAIL load"; exit 1; }
( umask 077; printf 'not a certificate\n' > "$D/c.pem"; printf 'not a key\n' > "$D/k.pem" ) ||
  { echo "FAIL setup files"; exit 1; }
"$SV" "$S" --port 0 --tls-cert "$D/c.pem" --tls-key "$D/k.pem" > "$D/out" 2> "$D/err" < /dev/null &
pid=$!
i=0
while kill -0 "$pid" 2> /dev/null && [ "$i" -lt 20 ]; do sleep 1; i=$((i + 1)); done
if kill -0 "$pid" 2> /dev/null; then kill -9 "$pid"; wait "$pid"; echo "FAIL the server still ran after 20 s"; exit 1; fi
wait "$pid"; rc=$?
echo "--- stdout"; sed 's/FAIL/F_AIL/g' "$D/out"; echo "--- stderr"; sed 's/FAIL/F_AIL/g' "$D/err"
[ "$rc" -eq 2 ] || { echo "FAIL graphstore_server --tls-cert exit $rc, want 2"; exit 1; }
grep -q -F 'built without TLS (configure with -DGRAPHSTORE_TLS=ON)' "$D/err" ||
  { echo "FAIL stderr lacks 'built without TLS (configure with -DGRAPHSTORE_TLS=ON)'"; exit 1; }
grep -q '^listening ' "$D/out" && { echo "FAIL the server bound and listened"; exit 1; }
echo "M-004-S7-dpvz PASS"
]=] sh $<TARGET_FILE:graphstore_server> $<TARGET_FILE:graphstore>
      ${CMAKE_CURRENT_BINARY_DIR}/M12_builtWithoutTls ${PROJECT_SOURCE_DIR}
  )
  set_tests_properties(M12_builtWithoutTls_M-004-S7-dpvz PROPERTIES
    TIMEOUT 120
    PASS_REGULAR_EXPRESSION "M-004-S7-dpvz PASS"
    FAIL_REGULAR_EXPRESSION "FAIL")
endif()

# M-004-S8-dpvz edge: the OpenSSL guard (openssl_guard_test.cmake), in every
# build.
add_test(NAME M12_opensslGuard_M-004-S8-dpvz
  COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/openssl_guard_test.cmake
)
set_tests_properties(M12_opensslGuard_M-004-S8-dpvz PROPERTIES
  PASS_REGULAR_EXPRESSION "M-004-S8-dpvz PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# The M12 docs and the committed m12_check.sh raw file
# (m12_docs_test.cmake).
add_test(NAME M12_docs_authTls
  COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/m12_docs_test.cmake
)
set_tests_properties(M12_docs_authTls PROPERTIES
  PASS_REGULAR_EXPRESSION "M12_docs PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

# M-004-S9-dpvz keep: graphstore_server with no --token-file and no TLS flag
# passes every tests/server_tools test, run as a nested ctest. RUN_SERIAL
# keeps it from sharing work dirs with a parallel run of the same tests.
add_test(NAME M12_serverToolsKeepPassing_M-004-S9-dpvz
  COMMAND sh -c [=[
ctest=$1; B=$2; D=$3
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
"$ctest" --test-dir "$B/tests/server_tools" --no-tests=error --output-on-failure \
  > "$D/run.txt" 2>&1
rc=$?
sed 's/FAIL/F_AIL/g' "$D/run.txt"
[ "$rc" -eq 0 ] || { echo "FAIL ctest tests/server_tools exit $rc"; exit 1; }
grep -qE '^100% tests passed' "$D/run.txt" ||
  { echo "FAIL ctest tests/server_tools did not pass every test"; exit 1; }
echo "M-004-S9-dpvz PASS"
]=] sh ${CMAKE_CTEST_COMMAND} ${CMAKE_BINARY_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/M12_serverToolsKeepPassing
)
set_tests_properties(M12_serverToolsKeepPassing_M-004-S9-dpvz PROPERTIES
  TIMEOUT 900
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M-004-S9-dpvz PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")

if(NOT GRAPHSTORE_TLS)
  return()
endif()

# TLS build only: the certificate helper and TlsTransport.
add_executable(graphstore_make_test_certs make_test_certs.cpp)
target_link_libraries(graphstore_make_test_certs PRIVATE OpenSSL::Crypto)
graphstore_target_warnings(graphstore_make_test_certs)

add_executable(m12_tls_tests tls_test.cpp m12_support.h)
target_link_libraries(m12_tls_tests PRIVATE graphstore_server_core OpenSSL::SSL OpenSSL::Crypto
  GTest::gtest_main)
target_compile_definitions(m12_tls_tests PRIVATE ${m12_program_definitions}
  GRAPHSTORE_M12_CERTS="$<TARGET_FILE:graphstore_make_test_certs>")
add_dependencies(m12_tls_tests graphstore_server graphstore_client graphstore
  graphstore_make_test_certs)
graphstore_target_warnings(m12_tls_tests)
gtest_discover_tests(m12_tls_tests TEST_PREFIX M12_TLS_ DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)
