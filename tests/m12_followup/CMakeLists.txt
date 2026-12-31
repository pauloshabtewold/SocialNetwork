include(GoogleTest)

# Follow-up tests for M12 (review and live-verify fix rounds). ctest names
# carry the M12F_ prefix; the tests that need TLS, built only with
# -DGRAPHSTORE_TLS=ON, carry M12_TLSF_ so tls.yml's '^(M12_|M8_)' runs them.
# They use the program helpers of tests/m12_auth.

# The token wipe helper of auth.h, in every build.
add_executable(m12_followup_tests wipe_test.cpp)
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

if(NOT GRAPHSTORE_TLS)
  return()
endif()

# TLS server slot bounds, the busy answer to a TLS client and SIGPIPE-free
# TLS writes. The certificates come from graphstore_make_test_certs of
# tests/m12_auth into each test's temp dir.
add_executable(m12_followup_tls_tests tls_followup_test.cpp)
target_include_directories(m12_followup_tls_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests/m12_auth)
target_link_libraries(m12_followup_tls_tests PRIVATE graphstore_server_core GTest::gtest_main)
target_compile_definitions(m12_followup_tls_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data"
  GRAPHSTORE_M12_SERVER="$<TARGET_FILE:graphstore_server>"
  GRAPHSTORE_M12_CLIENT="$<TARGET_FILE:graphstore_client>"
  GRAPHSTORE_M12_CLI="$<TARGET_FILE:graphstore>"
  GRAPHSTORE_M12_CERTS="$<TARGET_FILE:graphstore_make_test_certs>")
add_dependencies(m12_followup_tls_tests graphstore_server graphstore_client graphstore
  graphstore_make_test_certs)
graphstore_target_warnings(m12_followup_tls_tests)
gtest_discover_tests(m12_followup_tls_tests TEST_PREFIX M12_TLSF_ DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)
