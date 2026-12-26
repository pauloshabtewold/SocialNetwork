# cmake -P script behind the M_003_*_sxcl_* ctest tests (milestone 6
# measurements).
#   -DSOURCE_DIR=<repo root>
#   -DSCENARIO=<S1|S2|S3|S4|S5|S7>
#   -DWORK_DIR=<scratch dir>   (S5, S7)
# Scenarios:
#   M-003-S1-nqlr   docs/measurements.md names the eight m6 raw files and each
#                   exists with a first line 'args' equal to the arguments of
#                   its step of the documented bench_suite.sh run.
#   M-003-S2-nqlr   the m6 raw files hold the line counts and fixed fields the
#                   run's arguments give.
#   M-003-S3-nqlr   every m6 raw file that holds info lines reads
#                   build_type=Release, sanitizers=none and ndebug=yes (the
#                   info compiler= line is not checked).
#   M-003-S4-nqlr   the eleven milestone 3 to 5 sections of
#                   docs/measurements.md and the m3, m4 and m5 raw files keep
#                   their milestone 5 SHA-256.
#   M-003-S5-nqlr   the M6 trace check reports exactly the one untraced number
#                   of a generated tree; the Summary row check reports exactly
#                   the two swapped rows of a generated tree; on the real
#                   document both report nothing over thirty rows.
#   M-003-S7-nqlr   no tracked file holds a home-dir path (except the locked
#                   proofs_path line) or a suppressions option, and no tracked
#                   file name is a suppression file; a generated git repo with
#                   one such path is reported as exactly that file.
# The section, count and read_raw helpers are copied from
# tests/docs_concurrency/concurrency_docs_test.cmake, which is locked and so
# not included.

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR SCENARIO)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "measure_docs_test: -D${var}=... is required")
  endif()
endforeach()

set(failures 0)
set(measurements "docs/measurements.md")

# The documented bench_suite.sh run.
set(suite_args "build-release build-release/m6meas build-release/m6out --users 100000 --friendships 500000 --lookups 1000 --thread-lookups 30000 --seed 20261225 --recovery-ops 4096 --recovery-repeats 5 --small-users 2000 --small-friendships 10000 --queries 100 --slow-queries 10")

set(m6_files m6-suite.txt m6-load.txt m6-lookup-time.txt m6-read-threads.txt
             m6-recovery-time.txt m6-recovery-large.txt m6-graph-large.txt
             m6-graph-small.txt)

set(m6_headings
  "## Machine and build, milestone 6"
  "## Benchmark suite, milestone 6"
  "## Load, milestone 6"
  "## Lookup time, milestone 6"
  "## Read speed with 1, 2, 4 and 8 threads, milestone 6"
  "## Recovery time, milestone 6"
  "## Graph query time, milestone 6"
  "## Summary, milestone 6")

# Milestone 5 SHA-256 of each earlier section (main 195c0a7).
set(pin_sections
  "## Machine and build, milestone 4|41e7eb0771258bff96297589bc595b359543c15aff5065df9a2ab51a63809057"
  "## Lookup time|3da7ed2a6c55a0f6613fe0e457b059ba0f71b741179b8d518994720a4c903ff5"
  "## kill -9 loop, milestone 4|938f23e2773007a0edbd777ff2541d6f22f2501cf89f6552d9f8e85705ae581a"
  "## Recovery time, milestone 4|dee3875315291e0156fa278995bbc9506a9d14a9cf0406a6eaa40ee3c4a54061"
  "## Machine and build, milestone 3|8e0952b246f7e4dd1e1e7a847dc0065fc4f1e8ec1c529ed250a3cd31f9a6ddc7"
  "## Recovery time, milestone 3|58b52da951d67c94a9d53283642fa90f2b247cbb6c69d1fcd57186b08b63d9f8"
  "## kill -9 loop, milestone 3|917d92d5fc3a8da12e2cc2faf8911d4300f63b21ffc351f3c1713fa46f5c6025"
  "## Machine and build, milestone 5|0d812031f791ba48717f45050a6d770f0b840085a70630375caef1638310759b"
  "## Read speed with 1, 2, 4 and 8 threads|1ccb7f0c862dfa1ba793cd0e7d93fe5d9d494d17385dea2b0074e9787af53d3c"
  "## kill -9 loop with several writer threads, milestone 5|9d53530132263a0fa1c3919a4e6e7e548c1e6f1169bf7cd688ec657311ba941b"
  "## ThreadSanitizer suite, milestone 5|2210bf6b07c918bd8f137da5cd79f1004149ee90d0e8f400437d4bddccce088c")

# Milestone 5 SHA-256 of each earlier raw file (main 195c0a7).
set(pin_files
  "docs/measurements/m3-kill9-loop.txt|1ce5c7ea2406f6b1d7b03738530c80974cebb436280f76b4d40a358a53535a85"
  "docs/measurements/m3-recovery-time.txt|80b6f21eccfb15b042ef9d840da07d508f1dba8aa1f2d54095835ae74f35ca77"
  "docs/measurements/m4-kill9-loop.txt|2bb9eec4a395cd4f869592392478840dc8fc360e66874283f38c6543842b273e"
  "docs/measurements/m4-lookup-time.txt|09e7db7b723f824de060963792adcca44cc41e0f68a7326989f4e72640b12a38"
  "docs/measurements/m4-recovery-time.txt|0576eefc8a0328c2b847830338b56a0fbd611e0c01b62ad364f803103febd803"
  "docs/measurements/m5-kill9-threads.txt|9ebd9e8e4a77fcb9b5edc7d1dfa3bd97dcf7992d313774d1a53f260934534047"
  "docs/measurements/m5-read-threads.txt|f507dab0dd9f7e9eeb24b0a72f462f8a5c44df1d1e19ad4e572b78f8757e9cdf"
  "docs/measurements/m5-tsan-suite.txt|a93b4594400de2ac939efe09e8e71458f535fafcb013ad1239d337987cb658b4")

# The thirty Summary rows in order: raw file|line prefix|key.
set(summary_rows
  "m6-load.txt|load file=|users"
  "m6-load.txt|load file=|friendships"
  "m6-load.txt|load file=|friend_records"
  "m6-load.txt|load file=|read_us"
  "m6-load.txt|load file=|store_us"
  "m6-load.txt|open open_us=|open_us"
  "m6-lookup-time.txt|lookup kind=findUser path=index |median_ns"
  "m6-lookup-time.txt|lookup kind=findUser path=scan |median_ns"
  "m6-lookup-time.txt|lookup kind=friendsOf path=index |median_ns"
  "m6-lookup-time.txt|lookup kind=friendsOf path=scan |median_ns"
  "m6-lookup-time.txt|lookup kind=isFriend path=index |median_ns"
  "m6-lookup-time.txt|lookup kind=isFriend path=scan |median_ns"
  "m6-read-threads.txt|read threads=1 |lookups_per_sec"
  "m6-read-threads.txt|read threads=2 |lookups_per_sec"
  "m6-read-threads.txt|read threads=4 |lookups_per_sec"
  "m6-read-threads.txt|read threads=8 |lookups_per_sec"
  "m6-recovery-time.txt|repeat 1 verify |recovery_us"
  "m6-recovery-time.txt|repeat 2 verify |recovery_us"
  "m6-recovery-time.txt|repeat 3 verify |recovery_us"
  "m6-recovery-time.txt|repeat 4 verify |recovery_us"
  "m6-recovery-time.txt|repeat 5 verify |recovery_us"
  "m6-recovery-large.txt|recovery confirmed=|confirmed"
  "m6-recovery-large.txt|open open_us=|open_us"
  "m6-recovery-large.txt|open open_us=|records_replayed"
  "m6-graph-large.txt|query kind=path |median_ns"
  "m6-graph-large.txt|query kind=groups |median_ns"
  "m6-graph-small.txt|query kind=path |median_ns"
  "m6-graph-small.txt|query kind=groups |median_ns"
  "m6-graph-small.txt|query kind=suggest |median_ns"
  "m6-graph-small.txt|query kind=distance |median_ns")

macro(fail detail)
  message(SEND_ERROR "measure_docs_test [${SCENARIO}]: ${detail}")
  math(EXPR failures "${failures} + 1")
endmacro()

# Reads <rel> under <root> into <var> with a leading newline (so "\n#"
# matches a heading on line 1) and ';' replaced by ',' so list commands do
# not split matches. A missing file is a failure and yields "".
macro(read_doc_in var root rel)
  if(EXISTS "${root}/${rel}")
    file(READ "${root}/${rel}" _raw)
    string(REPLACE ";" "," _raw "${_raw}")
    set(${var} "\n${_raw}")
  else()
    fail("${rel} does not exist")
    set(${var} "")
  endif()
endmacro()

macro(read_doc var rel)
  read_doc_in(${var} "${SOURCE_DIR}" "${rel}")
endmacro()

# Sets <out> to the text after the first line equal to <heading> up to the
# next '## ' heading; "" when the heading is absent.
function(section out text heading)
  string(FIND "${text}" "\n${heading}\n" pos)
  if(pos EQUAL -1)
    set(${out} "" PARENT_SCOPE)
    return()
  endif()
  string(LENGTH "\n${heading}" hlen)
  math(EXPR start "${pos} + ${hlen}")
  string(SUBSTRING "${text}" ${start} -1 rest)
  string(FIND "${rest}" "\n## " next)
  if(NOT next EQUAL -1)
    string(SUBSTRING "${rest}" 0 ${next} rest)
  endif()
  set(${out} "${rest}" PARENT_SCOPE)
endfunction()

function(count_matches out regex text)
  string(REGEX MATCHALL "${regex}" hits "${text}")
  list(LENGTH hits n)
  set(${out} ${n} PARENT_SCOPE)
endfunction()

# Reads <root>/docs/measurements/<name> into <var> (no leading newline, ';'
# as ','). A missing file is a failure and yields "".
function(read_raw_in var root name)
  set(path "${root}/docs/measurements/${name}")
  set(raw "")
  if(EXISTS "${path}" AND NOT IS_DIRECTORY "${path}")
    file(READ "${path}" raw)
    string(REPLACE ";" "," raw "${raw}")
  else()
    fail("docs/measurements/${name} does not exist")
  endif()
  set(${var} "${raw}" PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

function(read_raw var name)
  read_raw_in(raw "${SOURCE_DIR}" "${name}")
  set(${var} "${raw}" PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# Sets <out> to the first line of <text>.
function(first_line out text)
  string(FIND "${text}" "\n" eol)
  if(eol EQUAL -1)
    set(${out} "${text}" PARENT_SCOPE)
  else()
    string(SUBSTRING "${text}" 0 ${eol} first)
    set(${out} "${first}" PARENT_SCOPE)
  endif()
endfunction()

# Fails unless <text> holds exactly <want> lines matching <regex> (which
# starts with '(^|\n)'); <what> names them.
function(expect_count name want regex text what)
  count_matches(n "${regex}" "${text}")
  if(NOT n EQUAL want)
    fail("docs/measurements/${name} holds ${n} ${what} lines, expected ${want}")
  endif()
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# The S3 checker. Appends to <out> one message per info build_type,
# sanitizers or ndebug line of raw file <name> (text <text>) that does not
# read Release, none and yes, per missing one of those lines when the file
# holds info lines, and per non-compiler line that names a sanitizer build.
# Sets <out>_info to TRUE when the file holds info lines.
function(check_release out name text)
  set(msgs "")
  string(REGEX MATCHALL "[^\n]+" lines "${text}")
  set(has_info FALSE)
  set(seen_build_type FALSE)
  set(seen_sanitizers FALSE)
  set(seen_ndebug FALSE)
  foreach(l IN LISTS lines)
    if(l MATCHES "^info ")
      set(has_info TRUE)
    endif()
    if(l MATCHES "^info compiler=")
      continue()
    endif()
    if(l MATCHES "^info build_type=")
      set(seen_build_type TRUE)
      if(NOT l STREQUAL "info build_type=Release")
        list(APPEND msgs "${name}: '${l}' is not 'info build_type=Release'")
      endif()
    elseif(l MATCHES "^info sanitizers=")
      set(seen_sanitizers TRUE)
      if(NOT l STREQUAL "info sanitizers=none")
        list(APPEND msgs "${name}: '${l}' is not 'info sanitizers=none'")
      endif()
    elseif(l MATCHES "^info ndebug=")
      set(seen_ndebug TRUE)
      if(NOT l STREQUAL "info ndebug=yes")
        list(APPEND msgs "${name}: '${l}' is not 'info ndebug=yes'")
      endif()
    elseif(l MATCHES "-fsanitize|build-[a-z]*san([^a-z]|$)")
      list(APPEND msgs "${name}: '${l}' names a sanitizer build")
    endif()
  endforeach()
  if(has_info)
    foreach(key build_type sanitizers ndebug)
      if(NOT seen_${key})
        list(APPEND msgs "${name}: holds info lines but no 'info ${key}=' line")
      endif()
    endforeach()
  endif()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
  set(${out}_info ${has_info} PARENT_SCOPE)
endfunction()

# The M6 trace check. Sets <out> to the numbers of two or more digits in the
# milestone 6 sections of <root>/docs/measurements.md that appear as a whole
# number in none of the m6 raw files those sections name; sets <out>_raw to
# the named m6 raw files that exist and <out>_sections to the number of
# milestone 6 headings found.
function(check_m6_traced out root)
  read_doc_in(doc "${root}" "${measurements}")
  set(text "")
  set(nsections 0)
  foreach(h IN LISTS m6_headings)
    string(FIND "${doc}" "\n${h}\n" at)
    if(NOT at EQUAL -1)
      math(EXPR nsections "${nsections} + 1")
      section(body "${doc}" "${h}")
      string(APPEND text "\n${body}")
    endif()
  endforeach()
  string(REGEX MATCHALL "(docs/)?measurements/m6-[A-Za-z0-9_.-]+" named "${text}")
  set(raw_found "")
  set(raw_numbers "")
  foreach(ref IN LISTS named)
    string(REGEX REPLACE "^(docs/)?measurements/" "" name "${ref}")
    string(REGEX REPLACE "[.]+$" "" name "${name}")
    set(path "${root}/docs/measurements/${name}")
    list(FIND raw_found "${name}" seen)
    if(seen EQUAL -1 AND EXISTS "${path}" AND NOT IS_DIRECTORY "${path}")
      list(APPEND raw_found "${name}")
      file(READ "${path}" raw)
      string(REPLACE ";" "," raw "${raw}")
      string(REGEX MATCHALL "[0-9]+" nums "${raw}")
      list(APPEND raw_numbers ${nums})
    endif()
  endforeach()
  list(REMOVE_DUPLICATES raw_numbers)
  set(untraced "")
  string(REGEX MATCHALL "[0-9]+" doc_numbers "${text}")
  foreach(num IN LISTS doc_numbers)
    if(num MATCHES "^[0-9][0-9]+$")
      list(FIND raw_numbers "${num}" found)
      list(FIND untraced "${num}" listed)
      if(found EQUAL -1 AND listed EQUAL -1)
        list(APPEND untraced "${num}")
      endif()
    endif()
  endforeach()
  set(${out} "${untraced}" PARENT_SCOPE)
  set(${out}_raw "${raw_found}" PARENT_SCOPE)
  set(${out}_sections ${nsections} PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# Sets <out> to the text inside one pair of backticks that is the whole of
# <cell> (spaces around allowed), or "" when <cell> is not one code span.
function(code_cell out cell)
  if(cell MATCHES "^ *`([^`]+)` *$")
    set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
  else()
    set(${out} "" PARENT_SCOPE)
  endif()
endfunction()

# The Summary row check. For each row of the '## Summary, milestone 6' table
# of <root>/docs/measurements.md, appends to <out> one message when its value
# cell is not the text after '<key>=' (up to the next space or end of line)
# on the line of its raw file starting with its line prefix (the last such
# line for m6-recovery-large.txt, the first otherwise), or when the row is
# malformed. Sets <out>_rows to the rows as 'raw file|line prefix|key'.
function(check_summary out root)
  set(msgs "")
  set(rows "")
  read_doc_in(doc "${root}" "${measurements}")
  string(FIND "${doc}" "\n## Summary, milestone 6\n" at)
  if(at EQUAL -1)
    list(APPEND msgs "${measurements} has no '## Summary, milestone 6' section")
  else()
    section(body "${doc}" "## Summary, milestone 6")
    string(REGEX MATCHALL "\n\\|[^\n]*" table "${body}")
    set(header "")
    foreach(line IN LISTS table)
      string(SUBSTRING "${line}" 1 -1 line)
      string(STRIP "${line}" line)
      if(header STREQUAL "")
        set(header "${line}")
        if(NOT line STREQUAL "| measurement | value | raw file | line | key |")
          list(APPEND msgs "Summary header is not '| measurement | value | raw file | line | key |': ${line}")
        endif()
        continue()
      endif()
      if(line MATCHES "^\\|[ :|-]+\\|$")
        continue()
      endif()
      if(NOT line MATCHES "^\\|(.*)\\|$")
        list(APPEND msgs "Summary row does not end with '|': ${line}")
        continue()
      endif()
      set(inner "${CMAKE_MATCH_1}")
      string(REPLACE "|" ";" cells "${inner}")
      list(LENGTH cells ncells)
      if(NOT ncells EQUAL 5)
        list(APPEND msgs "Summary row has ${ncells} cells, expected 5: ${line}")
        continue()
      endif()
      list(GET cells 0 measurement)
      list(GET cells 1 value)
      list(GET cells 2 file_cell)
      list(GET cells 3 prefix_cell)
      list(GET cells 4 key_cell)
      string(STRIP "${measurement}" measurement)
      string(STRIP "${value}" value)
      code_cell(file "${file_cell}")
      code_cell(prefix "${prefix_cell}")
      code_cell(key "${key_cell}")
      list(APPEND rows "${file}|${prefix}|${key}")
      if(measurement MATCHES "[0-9][0-9]")
        list(APPEND msgs "row '${measurement}': the measurement cell holds a number of two or more digits")
      endif()
      if(file STREQUAL "" OR prefix STREQUAL "" OR key STREQUAL "")
        list(APPEND msgs "row '${measurement}': raw file, line and key cells must each be one backticked text")
        continue()
      endif()
      set(path "${root}/docs/measurements/${file}")
      if(NOT EXISTS "${path}" OR IS_DIRECTORY "${path}")
        list(APPEND msgs "row '${measurement}': raw file docs/measurements/${file} does not exist")
        continue()
      endif()
      file(READ "${path}" raw)
      string(REPLACE ";" "," raw "${raw}")
      string(REGEX MATCHALL "[^\n]+" raw_lines "${raw}")
      set(picked "")
      set(line_found FALSE)
      foreach(rl IN LISTS raw_lines)
        string(FIND "${rl}" "${prefix}" p)
        if(p EQUAL 0)
          if(NOT line_found OR file STREQUAL "m6-recovery-large.txt")
            set(picked "${rl}")
          endif()
          set(line_found TRUE)
        endif()
      endforeach()
      if(NOT line_found)
        list(APPEND msgs "row '${measurement}': ${file} has no line starting '${prefix}'")
        continue()
      endif()
      string(REPLACE "." "\\." key_re "${key}")
      if(NOT " ${picked}" MATCHES " ${key_re}=([^ ]*)")
        list(APPEND msgs "row '${measurement}': the line of ${file} starting '${prefix}' has no '${key}=': ${picked}")
        continue()
      endif()
      set(want "${CMAKE_MATCH_1}")
      if(NOT value STREQUAL want)
        list(APPEND msgs "row '${measurement}': value '${value}' is not '${want}', the ${key} of the line of ${file} starting '${prefix}'")
      endif()
    endforeach()
    if(header STREQUAL "")
      list(APPEND msgs "'## Summary, milestone 6' holds no table")
    endif()
  endif()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
  set(${out}_rows "${rows}" PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# The S7 checker. Appends to <out> one 'file:line: text' message per tracked
# file of git repo <root> that holds a home-dir path (other than the locked
# 'set(proofs_path ' line of tests/docs_index/index_docs_test.cmake) or a
# suppressions option, and one 'file' message per tracked file name that is
# a suppression file. Both search strings are built from two pieces so this
# file never holds them.
function(check_tracked out root)
  set(msgs "")
  set(home "/Use")
  string(APPEND home "rs/")
  set(supp_opt "suppress")
  string(APPEND supp_opt "ions=")
  find_program(GIT_EXE git)
  if(NOT GIT_EXE)
    list(APPEND msgs "git not found")
  else()
    execute_process(COMMAND "${GIT_EXE}" -C "${root}" rev-parse --is-inside-work-tree
      RESULT_VARIABLE rc OUTPUT_VARIABLE inside ERROR_QUIET
      OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT rc EQUAL 0 OR NOT inside STREQUAL "true")
      list(APPEND msgs "${root} is not a git checkout")
    else()
      execute_process(COMMAND "${GIT_EXE}" -C "${root}" grep -n -F -e "${home}" -e "${supp_opt}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE hits ERROR_VARIABLE err)
      if(rc EQUAL 0)
        string(REPLACE ";" "," hits "${hits}")
        string(REGEX MATCHALL "[^\n]+" hit_lines "${hits}")
        foreach(h IN LISTS hit_lines)
          if(h MATCHES "^tests/docs_index/index_docs_test\\.cmake:[0-9]+:[ \t]*set\\(proofs_path ")
            continue()
          endif()
          list(APPEND msgs "${h}")
        endforeach()
      elseif(NOT rc EQUAL 1)
        list(APPEND msgs "git grep exited ${rc}: ${err}")
      endif()
      execute_process(COMMAND "${GIT_EXE}" -C "${root}" ls-files
        RESULT_VARIABLE rc OUTPUT_VARIABLE tracked ERROR_VARIABLE err)
      if(rc EQUAL 0)
        string(REPLACE ";" "," tracked "${tracked}")
        string(REGEX MATCHALL "[^\n]+" tracked_files "${tracked}")
        foreach(f IN LISTS tracked_files)
          if(f MATCHES "\\.supp$" OR f MATCHES "suppress")
            list(APPEND msgs "${f}")
          endif()
        endforeach()
      else()
        list(APPEND msgs "git ls-files exited ${rc}: ${err}")
      endif()
    endif()
  endif()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
endfunction()

# ---------------------------------------------------------------------------
# M-003-S1-nqlr
# ---------------------------------------------------------------------------
if(SCENARIO STREQUAL "S1")
  read_doc(doc "${measurements}")
  foreach(name IN LISTS m6_files)
    string(FIND "${doc}" "docs/measurements/${name}" at)
    if(at EQUAL -1)
      fail("${measurements} does not name docs/measurements/${name}")
    endif()
  endforeach()

  section(suite_doc "${doc}" "## Benchmark suite, milestone 6")
  string(FIND "${suite_doc}" "tools/bench/bench_suite.sh ${suite_args}" at)
  if(at EQUAL -1)
    fail("${measurements} '## Benchmark suite, milestone 6' does not hold the command 'tools/bench/bench_suite.sh ${suite_args}'")
  endif()

  # Step file|regex of its first line. The work dir of a step is any
  # repo-relative path under build-release/m6meas.
  set(wd "build-release/m6meas(/[^ ]+)?")
  set(step_args
    "m6-load.txt|^args build-release/tools/cli/graphstore ${wd} 100000 500000 20261225$"
    "m6-lookup-time.txt|^args build-release/tools/lookup/graphstore_lookup ${wd} 100000 500000 1000 20261225$"
    "m6-read-threads.txt|^args build-release/tools/lookup/graphstore_read_threads ${wd} 100000 500000 30000 20261225$"
    "m6-recovery-time.txt|^args build-release/tools/crash/graphstore_crash ${wd} 4096 5$"
    "m6-recovery-large.txt|^args build-release/tools/cli/graphstore ${wd} 100000 500000 20261225 4096$"
    "m6-graph-large.txt|^args build-release/tools/bench/graphstore_graph_bench ${wd} 100000 500000 100 0 20261225$"
    "m6-graph-small.txt|^args build-release/tools/bench/graphstore_graph_bench ${wd} 2000 10000 100 10 20261225$")

  read_raw(suite m6-suite.txt)
  if(EXISTS "${SOURCE_DIR}/docs/measurements/m6-suite.txt")
    first_line(first "${suite}")
    if(NOT first STREQUAL "args ${suite_args}")
      fail("docs/measurements/m6-suite.txt first line is not 'args ${suite_args}': ${first}")
    endif()
  endif()
  foreach(pair IN LISTS step_args)
    string(FIND "${pair}" "|" bar)
    string(SUBSTRING "${pair}" 0 ${bar} name)
    math(EXPR rstart "${bar} + 1")
    string(SUBSTRING "${pair}" ${rstart} -1 regex)
    read_raw(raw "${name}")
    if(EXISTS "${SOURCE_DIR}/docs/measurements/${name}")
      first_line(first "${raw}")
      if(NOT first MATCHES "${regex}")
        fail("docs/measurements/${name} first line '${first}' does not match '${regex}'")
      endif()
    endif()
  endforeach()

# ---------------------------------------------------------------------------
# M-003-S2-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S2")
  set(loaded_large "(^|\n)loaded users=100000 friendships=500000( [^\n]*)?(\n|$)")

  read_raw(load m6-load.txt)
  expect_count(m6-load.txt 1 "(^|\n)load file=[^\n]* users=100000 friendships=500000( [^\n]*)?(\n|$)" "${load}"
    "'load file=... users=100000 friendships=500000'")

  read_raw(lookup m6-lookup-time.txt)
  expect_count(m6-lookup-time.txt 6 "(^|\n)lookup [^\n]*" "${lookup}" "lookup")
  foreach(kind findUser friendsOf isFriend)
    foreach(path index scan)
      expect_count(m6-lookup-time.txt 1 "(^|\n)lookup kind=${kind} path=${path} n=1000 [^\n]*" "${lookup}"
        "'lookup kind=${kind} path=${path} n=1000'")
    endforeach()
  endforeach()
  expect_count(m6-lookup-time.txt 3 "(^|\n)agree [^\n]*" "${lookup}" "agree")
  expect_count(m6-lookup-time.txt 3 "(^|\n)agree [^\n]*equal=1(\n|$)" "${lookup}" "'agree ... equal=1'")
  expect_count(m6-lookup-time.txt 1 "${loaded_large}" "${lookup}" "'loaded users=100000 friendships=500000'")

  read_raw(reads m6-read-threads.txt)
  expect_count(m6-read-threads.txt 4 "(^|\n)read [^\n]*" "${reads}" "read")
  foreach(t 1 2 4 8)
    expect_count(m6-read-threads.txt 1 "(^|\n)read threads=${t} lookups=30000 [^\n]*" "${reads}"
      "'read threads=${t} lookups=30000'")
  endforeach()
  expect_count(m6-read-threads.txt 1 "(^|\n)agree [^\n]*" "${reads}" "agree")
  expect_count(m6-read-threads.txt 1 "(^|\n)agree equal=1(\n|$)" "${reads}" "'agree equal=1'")
  expect_count(m6-read-threads.txt 1 "${loaded_large}" "${reads}" "'loaded users=100000 friendships=500000'")

  read_raw(rtime m6-recovery-time.txt)
  expect_count(m6-recovery-time.txt 5 "(^|\n)repeat [^\n]*" "${rtime}" "repeat")
  foreach(r 1 2 3 4 5)
    expect_count(m6-recovery-time.txt 1 "(^|\n)repeat ${r} verify confirmed=4096 [^\n]* index=ok( [^\n]*)?(\n|$)" "${rtime}"
      "'repeat ${r} verify confirmed=4096 ... index=ok'")
  endforeach()

  read_raw(rlarge m6-recovery-large.txt)
  expect_count(m6-recovery-large.txt 1 "(^|\n)recovery [^\n]*" "${rlarge}" "recovery")
  expect_count(m6-recovery-large.txt 1 "(^|\n)recovery confirmed=4096 [^\n]* index=ok(\n|$)" "${rlarge}"
    "'recovery confirmed=4096 ... index=ok'")

  read_raw(glarge m6-graph-large.txt)
  expect_count(m6-graph-large.txt 2 "(^|\n)query [^\n]*" "${glarge}" "query")
  expect_count(m6-graph-large.txt 1 "(^|\n)query kind=path n=100 [^\n]*" "${glarge}" "'query kind=path n=100'")
  expect_count(m6-graph-large.txt 1 "(^|\n)query kind=groups n=100 [^\n]*" "${glarge}" "'query kind=groups n=100'")
  expect_count(m6-graph-large.txt 1 "${loaded_large}" "${glarge}" "'loaded users=100000 friendships=500000'")

  read_raw(gsmall m6-graph-small.txt)
  expect_count(m6-graph-small.txt 4 "(^|\n)query [^\n]*" "${gsmall}" "query")
  expect_count(m6-graph-small.txt 1 "(^|\n)query kind=path n=100 [^\n]*" "${gsmall}" "'query kind=path n=100'")
  expect_count(m6-graph-small.txt 1 "(^|\n)query kind=groups n=100 [^\n]*" "${gsmall}" "'query kind=groups n=100'")
  expect_count(m6-graph-small.txt 1 "(^|\n)query kind=suggest n=10 [^\n]*" "${gsmall}" "'query kind=suggest n=10'")
  expect_count(m6-graph-small.txt 1 "(^|\n)query kind=distance n=10 [^\n]*" "${gsmall}" "'query kind=distance n=10'")
  expect_count(m6-graph-small.txt 1 "(^|\n)loaded users=2000 friendships=10000( [^\n]*)?(\n|$)" "${gsmall}"
    "'loaded users=2000 friendships=10000'")

  read_raw(suite m6-suite.txt)
  expect_count(m6-suite.txt 7 "(^|\n)step [^\n]*" "${suite}" "step")
  string(FIND "${suite}" "\nstep load exit=0\nstep lookup-time exit=0\nstep read-threads exit=0\nstep recovery-time exit=0\nstep recovery-large exit=0\nstep graph-large exit=0\nstep graph-small exit=0" at)
  if(at EQUAL -1)
    fail("docs/measurements/m6-suite.txt does not hold the seven 'step <name> exit=0' lines load, lookup-time, read-threads, recovery-time, recovery-large, graph-large, graph-small in order")
  endif()

# ---------------------------------------------------------------------------
# M-003-S3-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S3")
  # The checker on a synthetic file: a Debug build_type line is the one
  # failure; the compiler line, which names -fsanitize, is not checked.
  set(found "")
  check_release(found m6-synthetic.txt
    "args x\ninfo compiler=clang -fsanitize=thread\ninfo build_type=Debug\ninfo sanitizers=none\ninfo ndebug=yes\n")
  if(NOT found STREQUAL "m6-synthetic.txt: 'info build_type=Debug' is not 'info build_type=Release'")
    fail("checker on the synthetic file reported '${found}', expected only its build_type=Debug line")
  endif()

  set(found "")
  set(any_info FALSE)
  foreach(name IN LISTS m6_files)
    read_raw(raw "${name}")
    check_release(found "${name}" "${raw}")
    if(found_info)
      set(any_info TRUE)
    endif()
  endforeach()
  foreach(msg IN LISTS found)
    fail("docs/measurements/${msg}")
  endforeach()
  if(NOT any_info)
    fail("no m6 raw file holds info lines")
  endif()

# ---------------------------------------------------------------------------
# M-003-S4-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S4")
  # Read without ';' replacement so the hashed bytes are the file's bytes.
  set(doc "")
  if(EXISTS "${SOURCE_DIR}/${measurements}")
    file(READ "${SOURCE_DIR}/${measurements}" doc)
    set(doc "\n${doc}")
  else()
    fail("${measurements} does not exist")
  endif()
  foreach(pair IN LISTS pin_sections)
    string(FIND "${pair}" "|" bar)
    string(SUBSTRING "${pair}" 0 ${bar} heading)
    math(EXPR wstart "${bar} + 1")
    string(SUBSTRING "${pair}" ${wstart} -1 want)
    string(FIND "${doc}" "\n${heading}\n" pos)
    if(pos EQUAL -1)
      fail("${measurements} has no heading line '${heading}'")
      continue()
    endif()
    math(EXPR start "${pos} + 1")
    string(SUBSTRING "${doc}" ${start} -1 rest)
    string(LENGTH "${heading}" hlen)
    string(SUBSTRING "${rest}" ${hlen} -1 after)
    string(FIND "${after}" "\n## " next)
    if(NOT next EQUAL -1)
      math(EXPR len "${hlen} + ${next} + 1")
      string(SUBSTRING "${rest}" 0 ${len} rest)
    endif()
    string(REGEX REPLACE "\n+$" "" rest "${rest}")
    string(APPEND rest "\n")
    string(SHA256 got "${rest}")
    if(NOT got STREQUAL want)
      fail("${measurements} section '${heading}' changed since milestone 5 (sha256 ${got})")
    endif()
  endforeach()
  foreach(pair IN LISTS pin_files)
    string(FIND "${pair}" "|" bar)
    string(SUBSTRING "${pair}" 0 ${bar} rel)
    math(EXPR wstart "${bar} + 1")
    string(SUBSTRING "${pair}" ${wstart} -1 want)
    if(EXISTS "${SOURCE_DIR}/${rel}" AND NOT IS_DIRECTORY "${SOURCE_DIR}/${rel}")
      file(SHA256 "${SOURCE_DIR}/${rel}" got)
      if(NOT got STREQUAL want)
        fail("${rel} changed since milestone 5 (sha256 ${got})")
      endif()
    else()
      fail("${rel} does not exist")
    endif()
  endforeach()

# ---------------------------------------------------------------------------
# M-003-S5-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S5")
  if(NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "measure_docs_test [S5]: -DWORK_DIR=... is required")
  endif()
  file(REMOVE_RECURSE "${WORK_DIR}")

  # Trace check on a generated tree: the milestone 6 section states 12 and
  # 4097 and its raw file holds 12 and 40970, so 4097 is the one untraced
  # number. 5555 sits in an earlier section, which the M6 check does not read.
  set(tree "${WORK_DIR}/trace")
  file(MAKE_DIRECTORY "${tree}/docs/measurements")
  file(WRITE "${tree}/docs/measurements.md"
    "# Measurements\n\n"
    "## Machine and build, milestone 5\n\nSynthetic 5555.\n\n"
    "## Load, milestone 6\n\n"
    "Raw output: `docs/measurements/m6-load.txt`.\n\n"
    "Values: 9, 12 and 4097.\n")
  file(WRITE "${tree}/docs/measurements/m6-load.txt" "12\n40970\n")
  check_m6_traced(untraced "${tree}")
  if(NOT untraced STREQUAL "4097")
    fail("M6 trace check on the generated tree reported '${untraced}' as untraced, expected exactly 4097")
  endif()
  if(NOT untraced_raw STREQUAL "m6-load.txt")
    fail("M6 trace check on the generated tree read raw files '${untraced_raw}', expected m6-load.txt")
  endif()

  # Summary row check on a generated tree: the two findUser medians are
  # swapped; the reopen row takes the last 'open open_us=' line (444, not the
  # earlier 333) and is correct.
  set(tree "${WORK_DIR}/summary")
  file(MAKE_DIRECTORY "${tree}/docs/measurements")
  file(WRITE "${tree}/docs/measurements.md"
    "# Measurements\n\n"
    "## Summary, milestone 6\n\n"
    "| measurement | value | raw file | line | key |\n"
    "| --- | --- | --- | --- | --- |\n"
    "| findUser median with index, nanoseconds | 222222 | `m6-lookup-time.txt` | `lookup kind=findUser path=index ` | `median_ns` |\n"
    "| findUser median without index (scan), nanoseconds | 111 | `m6-lookup-time.txt` | `lookup kind=findUser path=scan ` | `median_ns` |\n"
    "| loaded-store recovery reopen, microseconds | 444 | `m6-recovery-large.txt` | `open open_us=` | `open_us` |\n"
    "| loaded-store recovery, log records replayed | 12 | `m6-recovery-large.txt` | `open open_us=` | `records_replayed` |\n")
  file(WRITE "${tree}/docs/measurements/m6-lookup-time.txt"
    "lookup kind=findUser path=index n=3 min_ns=50 median_ns=111 p99_ns=900\n"
    "lookup kind=findUser path=scan n=3 min_ns=60 median_ns=222222 p99_ns=999999\n")
  file(WRITE "${tree}/docs/measurements/m6-recovery-large.txt"
    "open open_us=333 records_replayed=0\n"
    "recovery confirmed=7 index=ok\n"
    "open open_us=444 records_replayed=12\n")
  set(found "")
  check_summary(found "${tree}")
  list(LENGTH found nfound)
  if(NOT nfound EQUAL 2)
    fail("Summary row check on the generated tree reported ${nfound} rows, expected exactly the 2 swapped findUser rows: ${found}")
  else()
    list(GET found 0 first)
    list(GET found 1 second)
    if(NOT first MATCHES "^row 'findUser median with index, nanoseconds': value '222222' is not '111'")
      fail("first reported row is not the findUser index row: ${first}")
    endif()
    if(NOT second MATCHES "^row 'findUser median without index \\(scan\\), nanoseconds': value '111' is not '222222'")
      fail("second reported row is not the findUser scan row: ${second}")
    endif()
  endif()

  # The real document.
  check_m6_traced(untraced "${SOURCE_DIR}")
  if(NOT untraced_sections EQUAL 8)
    fail("${measurements} holds ${untraced_sections} of the 8 milestone 6 headings")
  endif()
  if(untraced_raw STREQUAL "")
    fail("the milestone 6 sections of ${measurements} name no existing m6 raw file under docs/measurements")
  endif()
  foreach(num IN LISTS untraced)
    fail("the milestone 6 sections of ${measurements} state ${num}, which no named m6 raw file (${untraced_raw}) holds as a whole number")
  endforeach()

  set(found "")
  check_summary(found "${SOURCE_DIR}")
  foreach(msg IN LISTS found)
    fail("${measurements} Summary: ${msg}")
  endforeach()
  list(LENGTH found_rows nrows)
  if(NOT nrows EQUAL 30)
    fail("${measurements} Summary table holds ${nrows} rows, expected 30")
  else()
    foreach(i RANGE 29)
      list(GET found_rows ${i} got)
      list(GET summary_rows ${i} want)
      if(NOT got STREQUAL want)
        math(EXPR rowno "${i} + 1")
        fail("${measurements} Summary row ${rowno} is '${got}' (raw file|line|key), expected '${want}'")
      endif()
    endforeach()
  endif()

# ---------------------------------------------------------------------------
# M-003-S7-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S7")
  if(NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "measure_docs_test [S7]: -DWORK_DIR=... is required")
  endif()

  # A generated git repo: one file holds a home-dir path, one holds the
  # locked proofs_path line at the locked file's path, one is clean.
  find_program(GIT_EXE git)
  file(REMOVE_RECURSE "${WORK_DIR}")
  file(MAKE_DIRECTORY "${WORK_DIR}/tests/docs_index" "${WORK_DIR}/docs")
  set(home "/Use")
  string(APPEND home "rs/")
  file(WRITE "${WORK_DIR}/docs/notes.md" "Run from ${home}someone/repo.\n")
  file(WRITE "${WORK_DIR}/tests/docs_index/index_docs_test.cmake"
    "  set(proofs_path \"${home}someone\")\n")
  file(WRITE "${WORK_DIR}/README.md" "Clean.\n")
  if(NOT GIT_EXE)
    fail("git not found")
  else()
    execute_process(COMMAND "${GIT_EXE}" init -q "${WORK_DIR}"
      RESULT_VARIABLE rc ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
      fail("git init in ${WORK_DIR} exited ${rc}: ${err}")
    endif()
    execute_process(COMMAND "${GIT_EXE}" -C "${WORK_DIR}" add -A
      RESULT_VARIABLE rc ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
      fail("git add in ${WORK_DIR} exited ${rc}: ${err}")
    endif()
  endif()
  set(found "")
  check_tracked(found "${WORK_DIR}")
  if(NOT found STREQUAL "docs/notes.md:1:Run from ${home}someone/repo.")
    fail("check on the generated repo reported '${found}', expected exactly docs/notes.md line 1")
  endif()

  # The real repo.
  set(found "")
  check_tracked(found "${SOURCE_DIR}")
  foreach(msg IN LISTS found)
    fail("tracked file holds a home-dir path or suppressions option, or is a suppression file: ${msg}")
  endforeach()

else()
  message(FATAL_ERROR "measure_docs_test: unknown SCENARIO '${SCENARIO}'")
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "measure_docs_test [${SCENARIO}]: ${failures} failure(s)")
endif()
message(STATUS "measure_docs_test [${SCENARIO}]: passed")
