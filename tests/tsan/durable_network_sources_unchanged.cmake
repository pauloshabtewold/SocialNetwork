# cmake -P script behind the M_002_S7_dsru ctest test.
#   -DSOURCE_DIR=<repo root>
# Scenario M-002-S7-dsru: tests/storage/durable_network_test.cpp and the
# network() callers in tools/crash keep the bytes they had before M-002. The
# file list and every file's SHA-256 are folded into one digest that is
# compared with a constant, so no git call is needed and a shallow clone runs
# the check too.

cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED SOURCE_DIR)
  message(FATAL_ERROR "durable_network_sources_unchanged: -DSOURCE_DIR=... is required")
endif()

set(expected_digest 73d917a43073748338cbb745007baa885a67e3c8d20d23e7eafc18c8c0ea94dc)

file(GLOB_RECURSE files RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/tools/crash/*")
list(APPEND files tests/storage/durable_network_test.cpp)
list(SORT files)

set(manifest "")
foreach(rel IN LISTS files)
  if(NOT EXISTS "${SOURCE_DIR}/${rel}")
    message(FATAL_ERROR "durable_network_sources_unchanged: ${rel} is missing")
  endif()
  file(SHA256 "${SOURCE_DIR}/${rel}" digest)
  string(APPEND manifest "${rel} ${digest}\n")
endforeach()
string(SHA256 actual "${manifest}")

if(NOT actual STREQUAL expected_digest)
  message(FATAL_ERROR "durable_network_sources_unchanged: digest ${actual} differs from "
    "${expected_digest}; files:\n${manifest}")
endif()
message(STATUS "durable_network_sources_unchanged: durable_network_test.cpp and tools/crash unchanged")
