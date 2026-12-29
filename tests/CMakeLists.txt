include(FetchContent)

FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
  GIT_SHALLOW TRUE
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

file(GLOB GRAPHSTORE_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/graph/*.cpp)

add_executable(graphstore_tests
  ${GRAPHSTORE_TEST_SOURCES}
  support/graph_fixture.cpp
)
target_include_directories(graphstore_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(graphstore_tests PRIVATE graphstore_graph GTest::gtest_main)
target_compile_definitions(graphstore_tests PRIVATE
  GRAPHSTORE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
)
graphstore_target_warnings(graphstore_tests)

gtest_discover_tests(graphstore_tests)

# M-003-S9-yrcj: src/ holds no new-expression or delete-expression.
add_test(NAME src_no_new_delete
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/graph/no_new_delete_test.cmake
)

# M-003-S10-yrcj: the M-001 characterization tests keep their assertions;
# graph_behavior_test.cpp and graph_property_test.cpp match their committed
# bytes.
add_test(NAME M_003_S10_yrcj_m001TestFilesUnchanged
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DCHECK=graph_behavior_test.cpp,graph_property_test.cpp
    -P ${CMAKE_CURRENT_SOURCE_DIR}/graph/locked_tests_unchanged.cmake
)

# M-002-S6-yrcj: every M-001 and M-003 test file keeps its assertions after
# the warning and sanitizer fixes; the suite passing proves they still hold.
add_test(NAME M_002_S6_yrcj_m001m003TestFilesUnchanged
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DCHECK=graph_behavior_test.cpp,graph_property_test.cpp,defects_test.cpp,ownership_test.cpp,roundtrip_property_test.cpp
    -P ${CMAKE_CURRENT_SOURCE_DIR}/graph/locked_tests_unchanged.cmake
)

# Scenarios proved by a build, git or CI command rather than a ctest test:
# M-001-S1-yrcj: `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug &&
#   cmake --build build -j2 && ctest --test-dir build` on a clean clone builds
#   graphstore_graph and graphstore_tests with no Qt and exits 0.
# M-001-S9-yrcj: `git log --follow --oneline src/graph/network.cpp` reaches the
#   initial commit 65e2f8f, `git ls-files` lists no .pro or .ui file and no
#   source of the removed Qt app or the old console program, and
#   `! git grep -nE '#include <[Q]|find_package[(]Qt'` exits 0.
# M-002-S1-yrcj: a push of the branch runs the three jobs of
#   .github/workflows/ci.yml, asan-ubsan, release and tsan, on ubuntu-latest,
#   and all three finish green.
# M-002-S4-yrcj: the release job of .github/workflows/ci.yml builds
#   graphstore_graph and graphstore_tests with gcc and -DGRAPHSTORE_WERROR=ON
#   and passes ctest.

add_subdirectory(tools)
add_subdirectory(sanitizer)
add_subdirectory(storage)
add_subdirectory(docs)
add_subdirectory(crash)
add_subdirectory(docs_wal)
