file(GLOB GRAPHSTORE_STORAGE_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)

add_executable(graphstore_storage_tests
  ${GRAPHSTORE_STORAGE_TEST_SOURCES}
  ../support/graph_fixture.cpp
)
target_include_directories(graphstore_storage_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(graphstore_storage_tests PRIVATE
  graphstore_db
  graphstore_storage
  GTest::gtest_main
)
target_compile_definitions(graphstore_storage_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../data"
)
graphstore_target_warnings(graphstore_storage_tests)

gtest_discover_tests(graphstore_storage_tests)

# Scenarios proved by a command rather than a test in this directory:
# M-001-S8-xfkd: with src/storage in the build, `sh tools/ci/check_std_only.sh src`
#   exits 0 and `ctest --test-dir build -R
#   'src_no_new_delete|check_std_only|M_003_S10_yrcj_m001TestFilesUnchanged|M_002_S6_yrcj_m001m003TestFilesUnchanged'`
#   passes.
# M-003-S11-xfkd: with src/db and the slotted page and user store in the
#   build, `sh tools/ci/check_std_only.sh src` exits 0 and `ctest --test-dir
#   build -R 'graphstore_tests|check_std_only|M_002_S8_yrcj_check_std_only_rejects_root_escape|src_no_new_delete|M_003_S10_yrcj_m001TestFilesUnchanged|M_002_S6_yrcj_m001m003TestFilesUnchanged'`
#   passes, and `git diff --exit-code <base> -- src/graph tests/graph
#   tests/tools` shows no change.

# M-003-S4-rzxd: network_store_test.cpp and the locked graph tests run in
# graphstore_storage_tests and graphstore_tests unchanged; this test checks
# that src/graph, tests/graph and network_store_test.cpp keep their bytes.
add_test(NAME M_003_S4_rzxd_graphSourcesUnchanged
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/graph_sources_unchanged.cmake
)
