include(GoogleTest)

# In-process tests of queued friendship changes against a store that holds
# one-direction friendships, as graphstore load can store them, and of
# applyBatch stopped after its closing record is written. ctest names carry
# the M10F_ prefix.
add_executable(m10_followup_tests one_direction_test.cpp txn_commit_crash_test.cpp)
target_link_libraries(m10_followup_tests PRIVATE graphstore_db GTest::gtest_main)
graphstore_target_warnings(m10_followup_tests)
gtest_discover_tests(m10_followup_tests TEST_PREFIX M10F_)
