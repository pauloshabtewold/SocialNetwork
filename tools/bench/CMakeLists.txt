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
