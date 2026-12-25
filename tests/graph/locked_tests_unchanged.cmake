# cmake -P script behind the M_003_S10_yrcj and M_002_S6_yrcj ctest tests.
#   -DSOURCE_DIR=<repo root>
#   -DCHECK=<comma-separated file names under tests/graph>
# Scenarios M-003-S10-yrcj and M-002-S6-yrcj: the M-001 and M-003 test files
# pass with their assertions unchanged. Each named file must hash to the
# SHA-256 of the blob its test-writer commit holds (M-001: 25933e4, M-003:
# e760012); the constants are compared with no git call, so a shallow clone
# runs the check too.

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR CHECK)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "locked_tests_unchanged: -D${var}=... is required")
  endif()
endforeach()

set(expected_graph_behavior_test.cpp
  67d84f56aa36cce4f38df5b3a88f38294abff8a8a1abb9c507e7c9907f152386)
set(expected_graph_property_test.cpp
  520d45891e70a50fd1698e4de8073ae01e7d0294f6d7254a481676eca56d87a8)
set(expected_defects_test.cpp
  57c778103bee065a5a0536b73f85e632b26f4df166ca7222a211624cb2ac498f)
set(expected_ownership_test.cpp
  4a7ae27bbe08146ec6ce52a5c5d9f55b272b77a4043da55916c6dde17dffb6ad)
set(expected_roundtrip_property_test.cpp
  3e2c4e4ed2c4177fe6a556e3703738674d9c381056a85c181cf8b108f94d9701)

string(REPLACE "," ";" names "${CHECK}")
set(failures 0)
foreach(name IN LISTS names)
  if(NOT DEFINED expected_${name})
    message(FATAL_ERROR "locked_tests_unchanged: no committed hash for '${name}'")
  endif()
  set(path "${SOURCE_DIR}/tests/graph/${name}")
  if(NOT EXISTS "${path}")
    message(SEND_ERROR "locked_tests_unchanged: ${path} is missing")
    math(EXPR failures "${failures} + 1")
    continue()
  endif()
  file(SHA256 "${path}" actual)
  if(NOT actual STREQUAL expected_${name})
    message(SEND_ERROR "locked_tests_unchanged: ${path} has SHA-256 ${actual}, "
      "committed tests have ${expected_${name}}")
    math(EXPR failures "${failures} + 1")
  endif()
endforeach()

if(failures GREATER 0)
  message(FATAL_ERROR "locked_tests_unchanged: ${failures} file(s) differ from the committed tests")
endif()
message(STATUS "locked_tests_unchanged: ${CHECK} match the committed tests")
