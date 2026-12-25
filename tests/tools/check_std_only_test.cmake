# cmake -P script behind the check_std_only ctest test.
#   -DSOURCE_DIR=<repo root>  -DWORK_DIR=<scratch dir under the build tree>
# Scenarios: M-002-S3-yrcj (Qt, third-party and POSIX angle includes) and
# M-002-S8-yrcj (quoted includes that do or do not name a file in the tree).

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR WORK_DIR)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "check_std_only_test: -D${var}=... is required")
  endif()
endforeach()

set(checker "${SOURCE_DIR}/tools/ci/check_std_only.sh")
set(graph_src "${SOURCE_DIR}/src/graph")
set(failures 0)

if(NOT IS_DIRECTORY "${graph_src}" OR NOT EXISTS "${graph_src}/network.cpp")
  message(FATAL_ERROR "check_std_only_test: ${graph_src}/network.cpp not found")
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
  message(SEND_ERROR "check_std_only_test [${name}]: ${detail}")
  math(EXPR failures "${failures} + 1")
endmacro()

function(fresh_graph_copy dest)
  file(REMOVE_RECURSE "${dest}")
  file(MAKE_DIRECTORY "${dest}")
  file(COPY "${graph_src}/" DESTINATION "${dest}")
endfunction()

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

# Copies src/graph, appends LINE to network.cpp, expects exit 1 and file:line.
function(expect_rejected name line)
  set(dir "${WORK_DIR}/${name}/graph")
  fresh_graph_copy("${dir}")
  append_line("${dir}/network.cpp" "${line}" line_no)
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

# M-002-S3-yrcj / M-002-S8-yrcj: the real src/graph, with its quoted project
# includes, is clean.
run_checker(clean "${graph_src}")
if(NOT clean_code EQUAL 0)
  fail_case("src_graph_clean" "expected exit 0 on ${graph_src}, got '${clean_code}'. Output:\n${clean_out}")
endif()

# M-002-S3-yrcj: a file whose only includes are the allow-listed POSIX headers.
set(posix_dir "${WORK_DIR}/posix_only")
file(MAKE_DIRECTORY "${posix_dir}")
file(WRITE "${posix_dir}/posix_only.cpp"
  "#include <fcntl.h>\n#include <unistd.h>\n#include <sys/stat.h>\n\nint posix_only() { return 0; }\n")
run_checker(posix "${posix_dir}")
if(NOT posix_code EQUAL 0)
  fail_case("posix_only" "expected exit 0, got '${posix_code}'. Output:\n${posix_out}")
endif()

# M-002-S8-yrcj: quoted includes resolve next to the including file or from
# the checked root.
set(quoted_dir "${WORK_DIR}/quoted_ok")
file(MAKE_DIRECTORY "${quoted_dir}/lib" "${quoted_dir}/sub")
file(WRITE "${quoted_dir}/lib/local.h" "#pragma once\n#include <vector>\n")
file(WRITE "${quoted_dir}/sub/shared.h" "#pragma once\n#include <string>\n")
file(WRITE "${quoted_dir}/lib/user.cpp"
  "#include \"local.h\"\n#include \"sub/shared.h\"\n#include <cstdio>\n\nint user_fn() { return 0; }\n")
run_checker(quoted "${quoted_dir}")
if(NOT quoted_code EQUAL 0)
  fail_case("quoted_resolvable" "expected exit 0, got '${quoted_code}'. Output:\n${quoted_out}")
endif()

# M-002-S3-yrcj: Qt angle include. The line is assembled from parts so this
# tracked file never contains the literal Qt angle-include text that the
# repository-wide static grep rejects.
string(CONCAT qt_angle_line "#include " "<" "QtCore/QString>")
expect_rejected("qt_angle" "${qt_angle_line}")

# M-002-S3-yrcj: third-party angle include.
expect_rejected("third_party_angle" "#include <boost/optional.hpp>")

# M-002-S8-yrcj: quoted include naming no file in the tree.
expect_rejected("qt_quoted" "#include \"QtCore/QString\"")

if(failures GREATER 0)
  message(FATAL_ERROR "check_std_only_test: ${failures} case(s) failed")
endif()
message(STATUS "check_std_only_test: all cases passed")
