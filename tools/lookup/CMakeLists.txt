# graphstore_lookup: times findUser, friendsOf and isFriend on the index path
# and the scan path of a real store, driven by lookup_time.sh.
add_executable(graphstore_lookup lookup_bench.cpp)
target_link_libraries(graphstore_lookup PRIVATE graphstore_storage)
# A CMake list would split the definition at each ';'.
string(REPLACE ";" "," graphstore_lookup_sanitize "${GRAPHSTORE_SANITIZE}")
target_compile_definitions(graphstore_lookup PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_lookup_sanitize}"
)
graphstore_target_warnings(graphstore_lookup)

# graphstore_read_threads: read speed with 1, 2, 4 and 8 threads on one
# shared store, driven by read_threads_time.sh.
add_executable(graphstore_read_threads read_threads_bench.cpp)
target_link_libraries(graphstore_read_threads PRIVATE graphstore_storage)
target_compile_definitions(graphstore_read_threads PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_lookup_sanitize}"
)
graphstore_target_warnings(graphstore_read_threads)
