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

add_subdirectory(tools)
add_subdirectory(sanitizer)
