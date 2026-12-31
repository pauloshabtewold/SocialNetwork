include(GoogleTest)

# In-process tests of a follower handle whose store took a shipped install
# that rebuilds no graph, of the lock file retry and of the checks a shipped
# batch passes before the store changes. ctest names carry the M11F_ prefix.
add_executable(m11_followup_tests
  broken_graph_test.cpp
  lock_retry_test.cpp
  shipped_check_test.cpp
)
target_link_libraries(m11_followup_tests PRIVATE graphstore_db GTest::gtest_main)
graphstore_target_warnings(m11_followup_tests)
gtest_discover_tests(m11_followup_tests TEST_PREFIX M11F_)
