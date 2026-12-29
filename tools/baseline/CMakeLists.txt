# graphstore_baseline: the same seeded dataset and warm lookups as
# graphstore_warm_lookup, answered by a std::unordered_map and by an on-disk
# SQLite database, driven by baseline_time.sh. This directory is added only
# with -DGRAPHSTORE_BASELINES=ON, so SQLite is never needed by the engine or
# any default target.
find_package(SQLite3 REQUIRED)

add_executable(graphstore_baseline baseline_bench.cpp)
# CMake 4.1 renamed the imported target to SQLite3::SQLite3 and deprecated
# the old name; older CMake has only SQLite::SQLite3.
if(TARGET SQLite3::SQLite3)
  set(graphstore_baseline_sqlite SQLite3::SQLite3)
else()
  set(graphstore_baseline_sqlite SQLite::SQLite3)
endif()
target_link_libraries(graphstore_baseline PRIVATE graphstore_storage ${graphstore_baseline_sqlite})
target_include_directories(graphstore_baseline PRIVATE
  ${PROJECT_SOURCE_DIR}/tools/lookup
  ${PROJECT_SOURCE_DIR}/tools/bench
)
# A CMake list would split the definition at each ';'.
string(REPLACE ";" "," graphstore_baseline_sanitize "${GRAPHSTORE_SANITIZE}")
target_compile_definitions(graphstore_baseline PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_baseline_sanitize}"
)
graphstore_target_warnings(graphstore_baseline)
