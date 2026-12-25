# cmake -P script behind the M_002_S8_yrcj_check_std_only_rejects_root_escape
# ctest test.
#   -DSOURCE_DIR=<repo root>  -DWORK_DIR=<scratch dir under the build tree>
# Scenario M-002-S8-yrcj: a quoted include passes only when the file it names
# resolves inside the checked root; one that climbs out with ".." is rejected
# even though the file exists, and one whose ".." stays inside the root passes.

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR WORK_DIR)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "check_std_only_escape_test: -D${var}=... is required")
  endif()
endforeach()

set(checker "${SOURCE_DIR}/tools/ci/check_std_only.sh")
set(graph_src "${SOURCE_DIR}/src/graph")
set(failures 0)

if(NOT IS_DIRECTORY "${graph_src}" OR NOT EXISTS "${graph_src}/network.cpp")
  message(FATAL_ERROR "check_std_only_escape_test: ${graph_src}/network.cpp not found")
endif()

# Runs the checker on DIR; sets <prefix>_code and <prefix>_out (stdout+stderr).
function(run_checker prefix dir)
  execute_process(
    COMMAND sh "${checker}" "${dir}"
    RESULT_VARIABLE code
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
  )
  set(${prefix}_code "${code}" PARENT_SCOPE)
  set(${prefix}_out "${out}${err}" PARENT_SCOPE)
endfunction()

macro(fail_case name detail)
  message(SEND_ERROR "check_std_only_escape_test [${name}]: ${detail}")
  math(EXPR failures "${failures} + 1")
endmacro()

# Appends LINE to FILE and returns its 1-based line number in <out_var>.
function(append_line file line out_var)
  file(READ "${file}" body)
  if(NOT body STREQUAL "" AND NOT body MATCHES "\n$")
    string(APPEND body "\n")
  endif()
  string(LENGTH "${body}" with_nl)
  string(REPLACE "\n" "" stripped "${body}")
  string(LENGTH "${stripped}" without_nl)
  math(EXPR line_no "${with_nl} - ${without_nl} + 1")
  string(APPEND body "${line}\n")
  file(WRITE "${file}" "${body}")
  set(${out_var} "${line_no}" PARENT_SCOPE)
endfunction()

# Expects exit 1 from the checker on DIR with 'network.cpp:LINE_NO' in its output.
function(expect_rejected name dir line_no)
  run_checker(r "${dir}")
  if(NOT r_code EQUAL 1)
    fail_case("${name}" "expected exit 1, got '${r_code}'. Output:\n${r_out}")
  endif()
  string(FIND "${r_out}" "network.cpp:${line_no}" hit)
  if(hit EQUAL -1)
    fail_case("${name}" "expected 'network.cpp:${line_no}' in output. Output:\n${r_out}")
  endif()
  set(failures "${failures}" PARENT_SCOPE)
endfunction()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# Layout mirrors the repository: <tree>/src/graph is the checked root and
# <tree>/build/_deps holds a fetched GoogleTest header outside it, so the
# include below names a file that exists relative to network.cpp.
set(tree "${WORK_DIR}/tree")
set(root "${tree}/src/graph")
set(gtest_header "${tree}/build/_deps/googletest-src/googletest/include/gtest/gtest.h")
file(MAKE_DIRECTORY "${root}")
file(COPY "${graph_src}/" DESTINATION "${root}")
get_filename_component(gtest_dir "${gtest_header}" DIRECTORY)
file(MAKE_DIRECTORY "${gtest_dir}")
file(WRITE "${gtest_header}" "#pragma once\n")

append_line("${root}/network.cpp"
  "#include \"../../build/_deps/googletest-src/googletest/include/gtest/gtest.h\""
  escape_line_no)
expect_rejected("dotdot_escape" "${root}" "${escape_line_no}")

# An absolute quoted path to the same existing header is outside the root too.
set(abs_dir "${WORK_DIR}/absolute/graph")
file(MAKE_DIRECTORY "${abs_dir}")
file(COPY "${graph_src}/" DESTINATION "${abs_dir}")
append_line("${abs_dir}/network.cpp" "#include \"${gtest_header}\"" abs_line_no)
expect_rejected("absolute_path" "${abs_dir}" "${abs_line_no}")

# A ".." that stays inside the checked root still resolves to a project file.
set(inside_dir "${WORK_DIR}/inside")
file(MAKE_DIRECTORY "${inside_dir}/lib" "${inside_dir}/sub")
file(WRITE "${inside_dir}/sub/shared.h" "#pragma once\n#include <string>\n")
file(WRITE "${inside_dir}/lib/user.cpp"
  "#include \"../sub/shared.h\"\n#include <cstdio>\n\nint user_fn() { return 0; }\n")
run_checker(inside "${inside_dir}")
if(NOT inside_code EQUAL 0)
  fail_case("dotdot_inside_root" "expected exit 0, got '${inside_code}'. Output:\n${inside_out}")
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "check_std_only_escape_test: ${failures} case(s) failed")
endif()
message(STATUS "check_std_only_escape_test: all cases passed")
