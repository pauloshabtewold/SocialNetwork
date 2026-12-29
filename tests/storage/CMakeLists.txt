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

# M7_Alloc replaces global operator new and delete, so it runs in its own
# executable; alloc/ is outside the non-recursive glob above. Sanitizer
# runtimes intercept allocation themselves, so it is built only without them.
if(NOT GRAPHSTORE_SANITIZE)
  add_executable(graphstore_alloc_tests alloc/lookup_alloc_test.cpp)
  target_include_directories(graphstore_alloc_tests PRIVATE ${PROJECT_SOURCE_DIR}/tools/lookup)
  target_link_libraries(graphstore_alloc_tests PRIVATE graphstore_storage GTest::gtest_main)
  # bench_data.h's inline printInfo reads these two definitions.
  target_compile_definitions(graphstore_alloc_tests PRIVATE
    GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    GRAPHSTORE_SANITIZE_LIST=""
  )
  graphstore_target_warnings(graphstore_alloc_tests)
  gtest_discover_tests(graphstore_alloc_tests)
endif()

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
# M-002-S9-pnvy: `ctest --test-dir build -j2` passes every Debug test unchanged,
#   buffer_pool_test, buffer_pool_concurrency_test, crc32_test, d6_guard_test,
#   index_lookup_test, durable_network_test, src_no_new_delete and
#   check_std_only on src included; page_test, wal_test,
#   index_meta_format_test and crc32_test pin the on-disk formats.

# M-002-S9-pnvy (keep): the buffer_pool_test, buffer_pool_concurrency_test,
# crc32_test, d6_guard_test, index_lookup_test and durable_network_test cases
# plus src_no_new_delete and check_std_only pass in a nested ctest, 27 of 27.
# RUN_SERIAL keeps the nested run from sharing work dirs with a parallel run
# of the same tests.
add_test(NAME M7_M002_S9_M-002-S9-pnvy_preexistingSuitesKeepPassing
  COMMAND sh -c [=[
ctest=$1; B=$2; D=$3
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
"$ctest" --test-dir "$B" -R '^((BufferPool|BufferPoolConcurrency|Crc32|D6Guards|IndexLookup|DurableNetwork)\.[A-Za-z0-9_]+|src_no_new_delete|check_std_only)$' --no-tests=error --output-on-failure > "$D/nested.txt" 2>&1
rc=$?
cat "$D/nested.txt"
[ "$rc" -eq 0 ] || { echo "FAIL nested ctest exit $rc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 27$' "$D/nested.txt" || { echo "FAIL not 27 of 27 kept tests passed"; exit 1; }
echo "M-002-S9-pnvy PASS"
]=] sh
    ${CMAKE_CTEST_COMMAND}
    ${CMAKE_BINARY_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/M7_M002_S9_M-002-S9-pnvy_preexistingSuitesKeepPassing
)
set_tests_properties(M7_M002_S9_M-002-S9-pnvy_preexistingSuitesKeepPassing PROPERTIES
  TIMEOUT 600
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M-002-S9-pnvy PASS")

# M-003-S4-rzxd: network_store_test.cpp and the locked graph tests run in
# graphstore_storage_tests and graphstore_tests unchanged; this test checks
# that src/graph, tests/graph and network_store_test.cpp keep their bytes.
add_test(NAME M_003_S4_rzxd_graphSourcesUnchanged
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/graph_sources_unchanged.cmake
)
