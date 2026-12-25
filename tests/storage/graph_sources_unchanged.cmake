# cmake -P script behind the M_003_S4_rzxd ctest test.
#   -DSOURCE_DIR=<repo root>
# Scenario M-003-S4-rzxd: src/graph, tests/graph and
# tests/storage/network_store_test.cpp keep the bytes they had before M-003.
# The file list and every file's SHA-256 are folded into one digest that is
# compared with a constant, so no git call is needed and a shallow clone runs
# the check too.

cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED SOURCE_DIR)
  message(FATAL_ERROR "graph_sources_unchanged: -DSOURCE_DIR=... is required")
endif()

set(expected_digest efdc2c42e3359202f90159164faa4e20709ba8514f2e91677475659ffbb668d1)

file(GLOB_RECURSE files RELATIVE "${SOURCE_DIR}"
  "${SOURCE_DIR}/src/graph/*"
  "${SOURCE_DIR}/tests/graph/*")
list(APPEND files tests/storage/network_store_test.cpp)
list(SORT files)

set(manifest "")
foreach(rel IN LISTS files)
  if(NOT EXISTS "${SOURCE_DIR}/${rel}")
    message(FATAL_ERROR "graph_sources_unchanged: ${rel} is missing")
  endif()
  file(SHA256 "${SOURCE_DIR}/${rel}" digest)
  string(APPEND manifest "${rel} ${digest}\n")
endforeach()
string(SHA256 actual "${manifest}")

if(NOT actual STREQUAL expected_digest)
  message(FATAL_ERROR "graph_sources_unchanged: digest ${actual} differs from ${expected_digest}; "
    "files:\n${manifest}")
endif()
message(STATUS "graph_sources_unchanged: src/graph, tests/graph and network_store_test.cpp unchanged")
