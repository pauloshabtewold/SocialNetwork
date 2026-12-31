include(GoogleTest)

# Follow-up tests for M12 (review and live-verify fix rounds). ctest names
# carry the M12F_ prefix; the tests that need TLS, built only with
# -DGRAPHSTORE_TLS=ON, carry M12_TLSF_ so tls.yml's '^(M12_|M8_)' runs them.
# They use the program helpers of tests/m12_auth.

# The token wipe helper of auth.h and the chunked reads of protocol.h, in
# every build.
add_executable(m12_followup_tests wipe_test.cpp read_chunk_test.cpp)
target_link_libraries(m12_followup_tests PRIVATE graphstore_server_core GTest::gtest_main)
graphstore_target_warnings(m12_followup_tests)
gtest_discover_tests(m12_followup_tests TEST_PREFIX M12F_ DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)

# graphstore_server follower flags and the follower's connect-failure line,
# in every build.
add_executable(m12_followup_flag_tests follow_flags_test.cpp)
target_include_directories(m12_followup_flag_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests/m12_auth)
target_link_libraries(m12_followup_flag_tests PRIVATE graphstore_server_core GTest::gtest_main)
target_compile_definitions(m12_followup_flag_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data"
  GRAPHSTORE_M12_SERVER="$<TARGET_FILE:graphstore_server>"
  GRAPHSTORE_M12_CLI="$<TARGET_FILE:graphstore>")
add_dependencies(m12_followup_flag_tests graphstore_server graphstore)
graphstore_target_warnings(m12_followup_flag_tests)
gtest_discover_tests(m12_followup_flag_tests TEST_PREFIX M12F_ DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)

# graphstore_server slot bounds (a trickling peer before auth, a client that
# stops reading), graphstore_client's open bound and the --max-connections
# cap, in every build.
add_executable(m12_followup_slot_tests slot_bounds_test.cpp)
target_include_directories(m12_followup_slot_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests/m12_auth)
target_link_libraries(m12_followup_slot_tests PRIVATE graphstore_server_core GTest::gtest_main)
target_compile_definitions(m12_followup_slot_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data"
  GRAPHSTORE_M12_SERVER="$<TARGET_FILE:graphstore_server>"
  GRAPHSTORE_M12_CLIENT="$<TARGET_FILE:graphstore_client>"
  GRAPHSTORE_M12_CLI="$<TARGET_FILE:graphstore>")
add_dependencies(m12_followup_slot_tests graphstore_server graphstore_client graphstore)
graphstore_target_warnings(m12_followup_slot_tests)
gtest_discover_tests(m12_followup_slot_tests TEST_PREFIX M12F_ DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)

if(NOT GRAPHSTORE_TLS)
  return()
endif()

# graphstore_make_sibling_certs: a CA with two server certificates it signed,
# one naming 127.0.0.1 and one naming 10.0.0.1, for the address check test.
add_executable(graphstore_make_sibling_certs make_sibling_certs.cpp)
target_link_libraries(graphstore_make_sibling_certs PRIVATE OpenSSL::Crypto)
graphstore_target_warnings(graphstore_make_sibling_certs)

# TLS server slot bounds, the busy answer to a TLS client, SIGPIPE-free TLS
# writes and the client's address check. The certificates come from
# graphstore_make_test_certs of tests/m12_auth and
# graphstore_make_sibling_certs into each test's temp dir.
add_executable(m12_followup_tls_tests tls_followup_test.cpp)
target_include_directories(m12_followup_tls_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests/m12_auth)
target_link_libraries(m12_followup_tls_tests PRIVATE graphstore_server_core GTest::gtest_main)
target_compile_definitions(m12_followup_tls_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data"
  GRAPHSTORE_M12_SERVER="$<TARGET_FILE:graphstore_server>"
  GRAPHSTORE_M12_CLIENT="$<TARGET_FILE:graphstore_client>"
  GRAPHSTORE_M12_CLI="$<TARGET_FILE:graphstore>"
  GRAPHSTORE_M12_CERTS="$<TARGET_FILE:graphstore_make_test_certs>"
  GRAPHSTORE_M12_SIBLING_CERTS="$<TARGET_FILE:graphstore_make_sibling_certs>")
add_dependencies(m12_followup_tls_tests graphstore_server graphstore_client graphstore
  graphstore_make_test_certs graphstore_make_sibling_certs)
graphstore_target_warnings(m12_followup_tls_tests)
gtest_discover_tests(m12_followup_tls_tests TEST_PREFIX M12_TLSF_ DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)
