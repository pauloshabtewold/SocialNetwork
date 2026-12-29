# graphstore_graph_bench: times path, groups, suggest and distance queries on
# a real DurableNetwork store, driven by graph_time.sh.
add_executable(graphstore_graph_bench graph_bench.cpp)
target_link_libraries(graphstore_graph_bench PRIVATE graphstore_db)
target_include_directories(graphstore_graph_bench PRIVATE ${PROJECT_SOURCE_DIR}/tools/lookup)
# A CMake list would split the definition at each ';'.
string(REPLACE ";" "," graphstore_graph_bench_sanitize "${GRAPHSTORE_SANITIZE}")
target_compile_definitions(graphstore_graph_bench PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_graph_bench_sanitize}"
)
graphstore_target_warnings(graphstore_graph_bench)

# graphstore_warm_lookup: times index lookups on a store whose pools hold
# every page, driven by warm_lookup_time.sh.
add_executable(graphstore_warm_lookup warm_lookup_bench.cpp)
target_link_libraries(graphstore_warm_lookup PRIVATE graphstore_storage)
target_include_directories(graphstore_warm_lookup PRIVATE
  ${PROJECT_SOURCE_DIR}/tools/lookup
  ${PROJECT_SOURCE_DIR}/tools/bench
)
target_compile_definitions(graphstore_warm_lookup PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_graph_bench_sanitize}"
)
graphstore_target_warnings(graphstore_warm_lookup)

# graphstore_open_time: times clean and log-replaying opens of a store and of
# a network, and CRC32 throughput, driven by open_time.sh.
add_executable(graphstore_open_time open_time_bench.cpp)
target_link_libraries(graphstore_open_time PRIVATE graphstore_db)
target_include_directories(graphstore_open_time PRIVATE
  ${PROJECT_SOURCE_DIR}/tools/lookup
  ${PROJECT_SOURCE_DIR}/tools/bench
)
target_compile_definitions(graphstore_open_time PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_graph_bench_sanitize}"
)
graphstore_target_warnings(graphstore_open_time)
