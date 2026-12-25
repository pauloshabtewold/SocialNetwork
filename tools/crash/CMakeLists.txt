add_executable(graphstore_crash crash_harness.cpp)
target_link_libraries(graphstore_crash PRIVATE graphstore_db)
target_compile_definitions(graphstore_crash PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${GRAPHSTORE_SANITIZE}"
)
graphstore_target_warnings(graphstore_crash)
