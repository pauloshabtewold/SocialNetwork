# graphstore_crash: the crash harness that kill9_loop.sh and recovery_time.sh
# drive. It is a real program, so the kill -9 proof kills the same code a user
# runs. The build type and sanitizer list are compiled in for its info mode,
# so every raw output names the build that produced it.
# crash_model.cpp holds the ops model the single-writer and threaded modes
# share; crash_threads.cpp holds write-threads and verify-threads.
add_executable(graphstore_crash crash_harness.cpp crash_model.cpp crash_threads.cpp)
target_link_libraries(graphstore_crash PRIVATE graphstore_db)
# A CMake list would split the definition at each ';'.
string(REPLACE ";" "," graphstore_crash_sanitize "${GRAPHSTORE_SANITIZE}")
target_compile_definitions(graphstore_crash PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_crash_sanitize}"
)
graphstore_target_warnings(graphstore_crash)
