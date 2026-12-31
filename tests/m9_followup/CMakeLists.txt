include(GoogleTest)

# In-process tests of the lock path of a no-create open: a store removed
# between the check before the lock and the check under it, and a lock file
# replaced between its open and its flock; and an index kept after its log
# was lost, rebuilt when the log is recreated. ctest names carry the M9F_
# prefix.
add_executable(m9_followup_tests lock_path_test.cpp lost_log_index_test.cpp)
target_link_libraries(m9_followup_tests PRIVATE graphstore_storage GTest::gtest_main)
graphstore_target_warnings(m9_followup_tests)
gtest_discover_tests(m9_followup_tests TEST_PREFIX M9F_)
