# cmake -P script behind the src_no_new_delete ctest test.
#   -DSOURCE_DIR=<repo root>
# M-003-S9-yrcj: src/ holds no new-expression or delete-expression; "= delete"
# declarations of special members are allowed.

cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED SOURCE_DIR)
  message(FATAL_ERROR "no_new_delete_test: -DSOURCE_DIR=... is required")
endif()

set(src_dir "${SOURCE_DIR}/src")
if(NOT EXISTS "${src_dir}/graph/network.cpp")
  message(FATAL_ERROR "no_new_delete_test: ${src_dir}/graph/network.cpp not found")
endif()

file(GLOB_RECURSE sources
  "${src_dir}/*.h" "${src_dir}/*.hpp" "${src_dir}/*.cpp" "${src_dir}/*.cc")

set(failures 0)
foreach(source IN LISTS sources)
  file(READ "${source}" body)
  # Comments and string literals are not code.
  string(REGEX REPLACE [=[/\*([^*]|\*+[^*/])*\*+/]=] " " body "${body}")
  string(REGEX REPLACE "//[^\n]*" "" body "${body}")
  string(REGEX REPLACE "\"([^\"\\\n]|\\\\.)*\"" "\"\"" body "${body}")
  # "= delete" declarations of special members are allowed.
  string(REGEX REPLACE "=[ \t\r\n]*delete" "= deleted_declaration" body "${body}")
  string(REPLACE ";" "," body "${body}")
  string(REPLACE "\n" ";" lines "${body}")
  foreach(line IN LISTS lines)
    if(line MATCHES [=[(^|[^A-Za-z0-9_])(new|delete)([^A-Za-z0-9_]|$)]=])
      message(SEND_ERROR "no_new_delete_test: ${source}: '${CMAKE_MATCH_2}' in: ${line}")
      math(EXPR failures "${failures} + 1")
    endif()
  endforeach()
endforeach()

if(failures GREATER 0)
  message(FATAL_ERROR "no_new_delete_test: ${failures} new/delete expression(s) in ${src_dir}")
endif()
message(STATUS "no_new_delete_test: no new or delete expressions in ${src_dir}")
