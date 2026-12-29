# cmake -P script behind the M7_M004_* ctest tests (milestone 7 docs and the
# after and baseline raw files).
#   -DSOURCE_DIR=<repo root>
#   -DSCENARIO=<S1|S2|S3|S4|S5|S6|S7|S8>
#   -DWORK_DIR=<scratch dir, emptied first>   (S1, S2, S5, S6, S7, S8)
# Scenarios:
#   M-004-S1-pnvy   every number of two or more digits in the milestone 7
#                   sections of docs/measurements.md is a whole number in an
#                   m7 raw file those sections name; on a generated tree the
#                   trace check reports exactly 7654321.
#   M-004-S2-pnvy   each row of the '## Summary, milestone 7' table has a value
#                   equal to the named field of the one raw line starting with
#                   its line text, no run of two or more digits in its
#                   measurement cell, and the 43 rows are the documented ones
#                   in order; on a generated tree the row check reports exactly
#                   the two rows whose values are swapped.
#   M-004-S3-pnvy   the m7-after and m7-baseline raw files hold the documented
#                   args lines and Release info lines, m7-after-suite.txt nine
#                   'step <name> exit=0' lines, per-kind warm hashes equal
#                   across m7-before, m7-after, m7-baseline-map and
#                   m7-baseline-sqlite, and data_reads=0 index_reads=0 on every
#                   graphstore warm line.
#   M-004-S4-pnvy   the m7-after warm medians of findUser, friendsOf and
#                   isFriend are below 10000 and at most the m7-before ones;
#                   the m7-after open summary medians are at most the
#                   m7-before ones.
#   M-004-S5-pnvy   on generated trees the trace check reports exactly 4242421,
#                   a number found only in an m6 raw file the section names,
#                   and the row check reports exactly the row whose line text
#                   starts two raw lines, with match count 2.
#   M-004-S6-pnvy   README '## Numbers' links every m6 and m7 raw file outside
#                   the generated block, Roadmap holds a '7. ... (done)' item,
#                   tools/bench/README.md has a '## Layout for M8' section
#                   naming the M7 bench pieces and holds no 'sqlite3' in any
#                   case; on generated copies the checks report exactly the
#                   missing m7-baseline-sqlite.txt link and exactly the one
#                   line naming SQLite3.
#   M-004-S7-pnvy   readme_numbers.sh on a copy of the tree without the
#                   '## Summary, milestone 7' section exits 1 with a stderr
#                   line naming it, and --write leaves README.md unchanged.
#   M-004-S8-pnvy   the D4 README checks read the milestone 7 summary and the
#                   m7 raw files: they pass on a copy of the tree without the
#                   milestone 6 summary and the m6 raw files, and fail naming
#                   milestone 7 on a copy without the milestone 7 summary.
# The section, read and code_cell helpers are copied from
# tests/docs_measure/measure_docs_test.cmake.

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR SCENARIO)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "m7_docs_test: -D${var}=... is required")
  endif()
endforeach()
if(NOT SCENARIO MATCHES "^S[34]$" AND NOT DEFINED WORK_DIR)
  message(FATAL_ERROR "m7_docs_test [${SCENARIO}]: -DWORK_DIR=... is required")
endif()

set(failures 0)
set(measurements "docs/measurements.md")
set(summary_heading "## Summary, milestone 7")

set(m7_headings
  "## Machine and build, milestone 7"
  "## Benchmark suite, milestone 7"
  "## Warm lookup time, milestone 7"
  "## Open and recovery time, milestone 7"
  "## Baselines, milestone 7"
  "## Cold lookups, read speed, load and graph queries, milestone 7"
  "${summary_heading}")

set(kinds findUser friendsOf isFriend)
set(open_kinds store-clean network-clean store-wal network-wal)
set(steps load lookup-time read-threads recovery-time recovery-large
          graph-large graph-small warm-lookup open-time)

set(m6_files m6-suite.txt m6-load.txt m6-lookup-time.txt m6-read-threads.txt
             m6-recovery-time.txt m6-recovery-large.txt m6-graph-large.txt
             m6-graph-small.txt)
set(m7_files m7-baseline-map.txt m7-baseline-sqlite.txt)
foreach(prefix m7-before m7-after)
  list(APPEND m7_files "${prefix}-suite.txt")
  foreach(s IN LISTS steps)
    list(APPEND m7_files "${prefix}-${s}.txt")
  endforeach()
endforeach()

# The 43 Summary rows in order: raw file|line prefix|key.
set(summary_rows
  "m7-after-load.txt|load file=|users"
  "m7-after-load.txt|load file=|friendships")
foreach(when before after)
  foreach(k IN LISTS kinds)
    list(APPEND summary_rows
      "m7-${when}-warm-lookup.txt|warm engine=graphstore kind=${k} |median_ns"
      "m7-${when}-warm-lookup.txt|warm engine=graphstore kind=${k} |p99_ns")
  endforeach()
endforeach()
foreach(e map sqlite)
  foreach(k IN LISTS kinds)
    list(APPEND summary_rows "m7-baseline-${e}.txt|warm engine=${e} kind=${k} |median_ns")
  endforeach()
endforeach()
foreach(k IN LISTS kinds)
  list(APPEND summary_rows "m7-after-lookup-time.txt|lookup kind=${k} path=index |median_ns")
endforeach()
foreach(t 1 2 4 8)
  list(APPEND summary_rows "m7-after-read-threads.txt|read threads=${t} |lookups_per_sec")
endforeach()
foreach(when before after)
  foreach(o IN LISTS open_kinds)
    list(APPEND summary_rows "m7-${when}-open-time.txt|open kind=${o} summary |median_us")
  endforeach()
endforeach()
list(APPEND summary_rows
  "m7-before-recovery-large.txt|open open_us=|open_us"
  "m7-after-recovery-large.txt|open open_us=|open_us"
  "m7-before-open-time.txt|crc32 bytes=|bytes_per_sec"
  "m7-after-open-time.txt|crc32 bytes=|bytes_per_sec"
  "m7-after-warm-lookup.txt|load load_us=|load_us"
  "m7-baseline-map.txt|load engine=map |load_us"
  "m7-baseline-sqlite.txt|load engine=sqlite |load_us"
  "m7-baseline-sqlite.txt|open engine=sqlite |open_us")

macro(fail detail)
  message(SEND_ERROR "m7_docs_test [${SCENARIO}]: ${detail}")
  math(EXPR failures "${failures} + 1")
endmacro()

# Reads <rel> under <root> into <var> with a leading newline (so "\n#"
# matches a heading on line 1) and ';' replaced by ','. A missing file is a
# failure and yields "".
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

# Sets <out> to <text> (read raw, no leading newline added) without the
# section that starts with the line <heading>: the heading line through the
# character before the next '\n## ', or through the end.
function(drop_section out text heading)
  set(t "\n${text}")
  string(FIND "${t}" "\n${heading}\n" pos)
  if(pos EQUAL -1)
    set(${out} "${text}" PARENT_SCOPE)
    return()
  endif()
  string(SUBSTRING "${t}" 0 ${pos} head)
  math(EXPR after "${pos} + 1")
  string(SUBSTRING "${t}" ${after} -1 rest)
  string(FIND "${rest}" "\n## " next)
  if(next EQUAL -1)
    set(tail "\n")
  else()
    string(SUBSTRING "${rest}" ${next} -1 tail)
  endif()
  set(t "${head}${tail}")
  string(SUBSTRING "${t}" 1 -1 t)
  set(${out} "${t}" PARENT_SCOPE)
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

# Reads docs/measurements/<name> under <root> into <var> as lines (';' as
# ','); sets <var>_ok to FALSE when the file is missing.
function(raw_lines var root name)
  set(path "${root}/docs/measurements/${name}")
  set(lines "")
  set(ok FALSE)
  if(EXISTS "${path}" AND NOT IS_DIRECTORY "${path}")
    file(READ "${path}" raw)
    string(REPLACE ";" "," raw "${raw}")
    string(REGEX MATCHALL "[^\n]+" lines "${raw}")
    set(ok TRUE)
  endif()
  set(${var} "${lines}" PARENT_SCOPE)
  set(${var}_ok ${ok} PARENT_SCOPE)
endfunction()

# Sets <out> to the value of <key> on the one line of raw file <name> that
# starts with <prefix>; on a missing file, no such line, more than one, or
# no '<key>=' field, fails naming it and sets <out> to "".
function(raw_field out name prefix key)
  set(${out} "" PARENT_SCOPE)
  raw_lines(lines "${SOURCE_DIR}" "${name}")
  if(NOT lines_ok)
    fail("docs/measurements/${name} does not exist")
    set(failures ${failures} PARENT_SCOPE)
    return()
  endif()
  set(n 0)
  set(picked "")
  foreach(l IN LISTS lines)
    string(FIND "${l}" "${prefix}" p)
    if(p EQUAL 0)
      math(EXPR n "${n} + 1")
      set(picked "${l}")
    endif()
  endforeach()
  if(NOT n EQUAL 1)
    fail("${n} lines of docs/measurements/${name} start '${prefix}', expected 1")
  elseif(NOT " ${picked}" MATCHES " ${key}=([^ ]*)")
    fail("the line of docs/measurements/${name} starting '${prefix}' has no '${key}=': ${picked}")
  else()
    set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
  endif()
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# The M7 trace check. Sets <out> to the numbers of two or more digits in the
# milestone 7 sections of <root>/docs/measurements.md that appear as a whole
# number in none of the m7 raw files those sections name; sets <out>_raw to
# the named m7 raw files that exist and <out>_sections to the number of
# milestone 7 headings found. Raw files are named by their file name, with or
# without a docs/measurements/ path; only names starting 'm7-' are read.
function(check_m7_traced out root)
  read_doc_in(doc "${root}" "${measurements}")
  set(text "")
  set(nsections 0)
  foreach(h IN LISTS m7_headings)
    string(FIND "${doc}" "\n${h}\n" at)
    if(NOT at EQUAL -1)
      math(EXPR nsections "${nsections} + 1")
      section(body "${doc}" "${h}")
      string(APPEND text "\n${body}")
    endif()
  endforeach()
  string(REGEX MATCHALL "m7-[A-Za-z0-9_-]+\\.txt" named "${text}")
  set(raw_found "")
  set(raw_numbers "")
  foreach(name IN LISTS named)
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

# The M7 Summary row check. For each row of the '## Summary, milestone 7'
# table of <root>/docs/measurements.md, appends to <out> one message when its
# measurement cell holds a run of two or more digits, when not exactly one
# line of its raw file starts with its line text ('row '<m>': <n> lines of
# <file> start '<prefix>', expected 1'), when its value cell is not the text
# after '<key>=' on that line, or when the row is malformed. Sets <out>_rows
# to the rows as 'raw file|line prefix|key'.
function(check_summary out root)
  set(msgs "")
  set(rows "")
  read_doc_in(doc "${root}" "${measurements}")
  string(FIND "${doc}" "\n${summary_heading}\n" at)
  if(at EQUAL -1)
    list(APPEND msgs "${measurements} has no '${summary_heading}' section")
  else()
    section(body "${doc}" "${summary_heading}")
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
      raw_lines(rlines "${root}" "${file}")
      if(NOT rlines_ok)
        list(APPEND msgs "row '${measurement}': raw file docs/measurements/${file} does not exist")
        continue()
      endif()
      set(picked "")
      set(nmatch 0)
      foreach(rl IN LISTS rlines)
        string(FIND "${rl}" "${prefix}" p)
        if(p EQUAL 0)
          set(picked "${rl}")
          math(EXPR nmatch "${nmatch} + 1")
        endif()
      endforeach()
      if(NOT nmatch EQUAL 1)
        list(APPEND msgs "row '${measurement}': ${nmatch} lines of ${file} start '${prefix}', expected 1")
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
      list(APPEND msgs "'${summary_heading}' holds no table")
    endif()
  endif()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
  set(${out}_rows "${rows}" PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# The S6 link check. Sets <out> to the raw file names of <root> (the m6 and
# m7 names listed above plus every docs/measurements/m6-*.txt and m7-*.txt)
# that the '## Numbers' section of <root>/README.md, outside the generated
# block, does not link as '](docs/measurements/<name>)'.
function(check_numbers_links out root)
  read_doc_in(readme "${root}" "README.md")
  section(numbers "${readme}" "## Numbers")
  string(FIND "${numbers}" "\n<!-- BEGIN generated by tools/docs/readme_numbers.sh" b)
  string(FIND "${numbers}" "\n<!-- END generated by tools/docs/readme_numbers.sh -->" e)
  if(NOT b EQUAL -1 AND e GREATER b)
    string(SUBSTRING "${numbers}" 0 ${b} before_block)
    string(SUBSTRING "${numbers}" ${e} -1 after_block)
    string(FIND "${after_block}" "-->" close)
    string(SUBSTRING "${after_block}" ${close} -1 after_block)
    set(numbers "${before_block}${after_block}")
  endif()
  file(GLOB present RELATIVE "${root}/docs/measurements"
    "${root}/docs/measurements/m6-*.txt" "${root}/docs/measurements/m7-*.txt")
  set(want ${m6_files} ${m7_files} ${present})
  list(REMOVE_DUPLICATES want)
  list(SORT want)
  set(missing "")
  foreach(name IN LISTS want)
    string(FIND "${numbers}" "](docs/measurements/${name})" at)
    if(at EQUAL -1)
      list(APPEND missing "${name}")
    endif()
  endforeach()
  set(${out} "${missing}" PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# The S6 bench README check. Sets <out> to the lines of <path> holding
# 'sqlite3' in any case, and <out>_layout to the messages for a missing
# '## Layout for M8' section or a name it does not hold.
function(check_bench_readme out path)
  set(lines_hit "")
  set(layout_msgs "")
  if(NOT EXISTS "${path}")
    set(layout_msgs "${path} does not exist")
  else()
    file(READ "${path}" text)
    string(REPLACE ";" "," text "${text}")
    string(REGEX MATCHALL "[^\n]+" lines "${text}")
    foreach(l IN LISTS lines)
      string(TOLOWER "${l}" low)
      string(FIND "${low}" "sqlite3" at)
      if(NOT at EQUAL -1)
        list(APPEND lines_hit "${l}")
      endif()
    endforeach()
    string(FIND "\n${text}" "\n## Layout for M8\n" at)
    if(at EQUAL -1)
      list(APPEND layout_msgs "no '## Layout for M8' section")
    else()
      section(layout "\n${text}" "## Layout for M8")
      foreach(name m7_suite.sh graphstore_warm_lookup graphstore_open_time tools/baseline GRAPHSTORE_BASELINES)
        string(FIND "${layout}" "${name}" at)
        if(at EQUAL -1)
          list(APPEND layout_msgs "'## Layout for M8' does not name ${name}")
        endif()
      endforeach()
    endif()
  endif()
  set(${out} "${lines_hit}" PARENT_SCOPE)
  set(${out}_layout "${layout_msgs}" PARENT_SCOPE)
endfunction()

# Copies README.md, docs/measurements.md, every file directly under
# docs/measurements whose name matches <raw_glob>, and tools/docs into <tree>
# (emptied first); docs/measurements.md is written as <doc_text>.
function(copy_tree tree doc_text raw_glob)
  file(REMOVE_RECURSE "${tree}")
  file(MAKE_DIRECTORY "${tree}/docs/measurements" "${tree}/tools")
  file(COPY "${SOURCE_DIR}/README.md" DESTINATION "${tree}")
  file(COPY "${SOURCE_DIR}/tools/docs" DESTINATION "${tree}/tools")
  file(WRITE "${tree}/docs/measurements.md" "${doc_text}")
  file(GLOB raws LIST_DIRECTORIES false "${SOURCE_DIR}/docs/measurements/${raw_glob}")
  if(raws)
    file(COPY ${raws} DESTINATION "${tree}/docs/measurements")
  endif()
endfunction()

# ---------------------------------------------------------------------------
# M-004-S1-pnvy
# ---------------------------------------------------------------------------
if(SCENARIO STREQUAL "S1")
  file(REMOVE_RECURSE "${WORK_DIR}")

  # Generated tree: the milestone 7 section states 12 and 7654321 and names
  # its raw file, which holds 12 and 76543210, so 7654321 is the one
  # untraced number. 5555 sits in a milestone 6 section, which is not read.
  set(tree "${WORK_DIR}/trace")
  file(MAKE_DIRECTORY "${tree}/docs/measurements")
  file(WRITE "${tree}/docs/measurements.md"
    "# Measurements\n\n"
    "## Load, milestone 6\n\nSynthetic 5555.\n\n"
    "## Warm lookup time, milestone 7\n\n"
    "Raw output: `docs/measurements/m7-after-warm-lookup.txt`.\n\n"
    "Values: 9, 12 and 7654321.\n")
  file(WRITE "${tree}/docs/measurements/m7-after-warm-lookup.txt" "12\n76543210\n")
  check_m7_traced(untraced "${tree}")
  if(NOT untraced STREQUAL "7654321")
    fail("M7 trace check on the generated tree reported '${untraced}' as untraced, expected exactly 7654321")
  endif()
  if(NOT untraced_raw STREQUAL "m7-after-warm-lookup.txt")
    fail("M7 trace check on the generated tree read raw files '${untraced_raw}', expected m7-after-warm-lookup.txt")
  endif()

  # The real document.
  check_m7_traced(untraced "${SOURCE_DIR}")
  if(NOT untraced_sections EQUAL 7)
    fail("${measurements} holds ${untraced_sections} of the 7 milestone 7 headings")
  endif()
  if(untraced_raw STREQUAL "")
    fail("the milestone 7 sections of ${measurements} name no existing m7 raw file under docs/measurements")
  endif()
  foreach(num IN LISTS untraced)
    fail("the milestone 7 sections of ${measurements} state ${num}, which no named m7 raw file (${untraced_raw}) holds as a whole number")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S2-pnvy
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S2")
  file(REMOVE_RECURSE "${WORK_DIR}")

  # Generated tree: the before findUser median and tail values are swapped;
  # the after findUser median row is correct.
  set(tree "${WORK_DIR}/summary")
  file(MAKE_DIRECTORY "${tree}/docs/measurements")
  file(WRITE "${tree}/docs/measurements.md"
    "# Measurements\n\n"
    "${summary_heading}\n\n"
    "| measurement | value | raw file | line | key |\n"
    "| --- | --- | --- | --- | --- |\n"
    "| warm findUser median, before, nanoseconds | 222222 | `m7-before-warm-lookup.txt` | `warm engine=graphstore kind=findUser ` | `median_ns` |\n"
    "| warm findUser nearest-rank tail, before, nanoseconds | 111 | `m7-before-warm-lookup.txt` | `warm engine=graphstore kind=findUser ` | `p99_ns` |\n"
    "| warm findUser median, after, nanoseconds | 77 | `m7-after-warm-lookup.txt` | `warm engine=graphstore kind=findUser ` | `median_ns` |\n")
  file(WRITE "${tree}/docs/measurements/m7-before-warm-lookup.txt"
    "warm engine=graphstore kind=findUser n=3 min_ns=50 median_ns=111 p99_ns=222222 max_ns=222222 total_ns=222383 data_reads=0 index_reads=0 hash=9\n"
    "batch engine=graphstore kind=findUser n=3 total_ns=600 mean_ns=200\n")
  file(WRITE "${tree}/docs/measurements/m7-after-warm-lookup.txt"
    "warm engine=graphstore kind=findUser n=3 min_ns=50 median_ns=77 p99_ns=90 max_ns=90 total_ns=217 data_reads=0 index_reads=0 hash=9\n")
  set(found "")
  check_summary(found "${tree}")
  list(LENGTH found nfound)
  if(NOT nfound EQUAL 2)
    fail("Summary row check on the generated tree reported ${nfound} rows, expected exactly the 2 swapped rows: ${found}")
  else()
    list(GET found 0 first)
    list(GET found 1 second)
    if(NOT first MATCHES "^row 'warm findUser median, before, nanoseconds': value '222222' is not '111'")
      fail("first reported row is not the before findUser median row: ${first}")
    endif()
    if(NOT second MATCHES "^row 'warm findUser nearest-rank tail, before, nanoseconds': value '111' is not '222222'")
      fail("second reported row is not the before findUser tail row: ${second}")
    endif()
  endif()

  # The real document.
  set(found "")
  check_summary(found "${SOURCE_DIR}")
  foreach(msg IN LISTS found)
    fail("${measurements} Summary, milestone 7: ${msg}")
  endforeach()
  list(LENGTH found_rows nrows)
  list(LENGTH summary_rows nwant)
  if(NOT nrows EQUAL nwant)
    fail("${measurements} '${summary_heading}' table holds ${nrows} rows, expected ${nwant}")
  else()
    math(EXPR last "${nwant} - 1")
    foreach(i RANGE ${last})
      list(GET found_rows ${i} got)
      list(GET summary_rows ${i} want)
      if(NOT got STREQUAL want)
        math(EXPR rowno "${i} + 1")
        fail("${measurements} '${summary_heading}' row ${rowno} is '${got}' (raw file|line|key), expected '${want}'")
      endif()
    endforeach()
  endif()

# ---------------------------------------------------------------------------
# M-004-S3-pnvy
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S3")
  set(raw_dir "${SOURCE_DIR}/docs/measurements")
  set(after_args "build-release build-release/m7meas-after build-release/m7out-after --prefix m7-after --users 1000000 --friendships 5000000 --lookups 1000 --warm-lookups 100000 --thread-lookups 30000 --seed 20261225 --recovery-ops 4096 --recovery-repeats 5 --open-repeats 3 --crc-bytes 67108864 --small-users 2000 --small-friendships 10000 --queries 100 --slow-queries 10")

  # step|program|trailing arguments of the step's args line
  set(step_args
    "load|build-release/tools/cli/graphstore|1000000 5000000 20261225"
    "lookup-time|build-release/tools/lookup/graphstore_lookup|1000000 5000000 1000 20261225"
    "read-threads|build-release/tools/lookup/graphstore_read_threads|1000000 5000000 30000 20261225"
    "recovery-time|build-release/tools/crash/graphstore_crash|4096 5"
    "recovery-large|build-release/tools/cli/graphstore|1000000 5000000 20261225 4096"
    "graph-large|build-release/tools/bench/graphstore_graph_bench|1000000 5000000 100 0 20261225"
    "graph-small|build-release/tools/bench/graphstore_graph_bench|2000 10000 100 10 20261225"
    "warm-lookup|build-release/tools/bench/graphstore_warm_lookup|1000000 5000000 100000 20261225"
    "open-time|build-release/tools/bench/graphstore_open_time|1000000 5000000 20261225 4096 3 67108864")

  # Checks that <name> holds info build_type, sanitizers and ndebug lines and
  # each reads Release, none and yes.
  function(expect_release name lines)
    foreach(pair "build_type|Release" "sanitizers|none" "ndebug|yes")
      string(REPLACE "|" ";" kv "${pair}")
      list(GET kv 0 key)
      list(GET kv 1 value)
      set(all 0)
      set(good 0)
      foreach(l IN LISTS lines)
        if(l MATCHES "^info ${key}=")
          math(EXPR all "${all} + 1")
          if(l STREQUAL "info ${key}=${value}")
            math(EXPR good "${good} + 1")
          endif()
        endif()
      endforeach()
      if(all EQUAL 0)
        fail("docs/measurements/${name} has no 'info ${key}=' line")
      elseif(NOT all EQUAL good)
        fail("docs/measurements/${name} has an 'info ${key}=' line that is not 'info ${key}=${value}'")
      endif()
    endforeach()
    set(failures ${failures} PARENT_SCOPE)
  endfunction()

  # The after suite file.
  raw_lines(lines "${SOURCE_DIR}" "m7-after-suite.txt")
  if(NOT lines_ok)
    fail("no docs/measurements/m7-after-suite.txt")
  else()
    set(want "args ${after_args}")
    foreach(s IN LISTS steps)
      list(APPEND want "step ${s} exit=0")
    endforeach()
    if(NOT lines STREQUAL want)
      fail("docs/measurements/m7-after-suite.txt is not the documented args line followed by the nine 'step <name> exit=0' lines in suite order: '${lines}'")
    endif()
  endif()

  # The after step files.
  foreach(entry IN LISTS step_args)
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 0 step)
    list(GET parts 1 program)
    list(GET parts 2 tail)
    set(name "m7-after-${step}.txt")
    raw_lines(lines "${SOURCE_DIR}" "${name}")
    if(NOT lines_ok)
      fail("no docs/measurements/${name}")
      continue()
    endif()
    list(GET lines 0 first)
    if(NOT first MATCHES "^args ${program} build-release/m7meas-after/[^ ]+ ${tail}$")
      fail("docs/measurements/${name} first line '${first}' is not 'args ${program} build-release/m7meas-after/<workdir> ${tail}'")
    endif()
    expect_release("${name}" "${lines}")
  endforeach()

  # The baseline files.
  foreach(e map sqlite)
    set(name "m7-baseline-${e}.txt")
    raw_lines(lines "${SOURCE_DIR}" "${name}")
    if(NOT lines_ok)
      fail("no docs/measurements/${name}")
      continue()
    endif()
    list(GET lines 0 first)
    set(want "args build-baseline/tools/baseline/graphstore_baseline build-baseline/m7meas-${e} ${e} 1000000 5000000 100000 20261225")
    if(NOT first STREQUAL want)
      fail("docs/measurements/${name} first line '${first}' is not '${want}'")
    endif()
    expect_release("${name}" "${lines}")
  endforeach()

  # Per-kind warm hashes across the four files.
  set(hash_files
    "m7-before-warm-lookup.txt|graphstore"
    "m7-after-warm-lookup.txt|graphstore"
    "m7-baseline-map.txt|map"
    "m7-baseline-sqlite.txt|sqlite")
  foreach(k IN LISTS kinds)
    set(hashes "")
    foreach(entry IN LISTS hash_files)
      string(REPLACE "|" ";" parts "${entry}")
      list(GET parts 0 name)
      list(GET parts 1 engine)
      raw_lines(lines "${SOURCE_DIR}" "${name}")
      if(NOT lines_ok)
        fail("no docs/measurements/${name}")
        continue()
      endif()
      set(n 0)
      set(hash "")
      foreach(l IN LISTS lines)
        if(l MATCHES "^warm engine=${engine} kind=${k} ")
          math(EXPR n "${n} + 1")
          if(" ${l}" MATCHES " hash=([^ ]+)")
            set(hash "${CMAKE_MATCH_1}")
          endif()
        endif()
      endforeach()
      if(NOT n EQUAL 1 OR hash STREQUAL "")
        fail("docs/measurements/${name} holds ${n} 'warm engine=${engine} kind=${k} ' lines with hash '${hash}', expected one line with a hash")
        continue()
      endif()
      list(APPEND hashes "${name}=${hash}")
      if(NOT DEFINED first_hash_${k})
        set(first_hash_${k} "${hash}")
      elseif(NOT hash STREQUAL first_hash_${k})
        set(hash_mismatch_${k} TRUE)
      endif()
    endforeach()
    if(hash_mismatch_${k})
      fail("warm ${k} hashes differ across the four files: ${hashes}")
    endif()
  endforeach()

  # Every graphstore warm line reads data_reads=0 index_reads=0.
  foreach(when before after)
    set(name "m7-${when}-warm-lookup.txt")
    raw_lines(lines "${SOURCE_DIR}" "${name}")
    if(NOT lines_ok)
      continue()
    endif()
    set(all 0)
    foreach(l IN LISTS lines)
      if(l MATCHES "^warm engine=graphstore ")
        math(EXPR all "${all} + 1")
        if(NOT " ${l} " MATCHES " data_reads=0 " OR NOT " ${l} " MATCHES " index_reads=0 ")
          fail("docs/measurements/${name}: '${l}' does not read data_reads=0 index_reads=0")
        endif()
      endif()
    endforeach()
    if(NOT all EQUAL 3)
      fail("docs/measurements/${name} holds ${all} 'warm engine=graphstore' lines, expected 3")
    endif()
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S4-pnvy
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S4")
  foreach(k IN LISTS kinds)
    raw_field(before "m7-before-warm-lookup.txt" "warm engine=graphstore kind=${k} " median_ns)
    raw_field(after "m7-after-warm-lookup.txt" "warm engine=graphstore kind=${k} " median_ns)
    if(after STREQUAL "" OR before STREQUAL "")
      continue()
    endif()
    if(NOT after MATCHES "^[0-9]+$" OR NOT before MATCHES "^[0-9]+$")
      fail("warm ${k} median_ns values are not whole numbers: before '${before}', after '${after}'")
      continue()
    endif()
    if(NOT after LESS 10000)
      fail("m7-after warm ${k} median_ns=${after} is not below 10000")
    endif()
    if(after GREATER before)
      fail("m7-after warm ${k} median_ns=${after} is above the m7-before median_ns=${before}")
    endif()
  endforeach()
  foreach(o IN LISTS open_kinds)
    raw_field(before "m7-before-open-time.txt" "open kind=${o} summary " median_us)
    raw_field(after "m7-after-open-time.txt" "open kind=${o} summary " median_us)
    if(after STREQUAL "" OR before STREQUAL "")
      continue()
    endif()
    if(NOT after MATCHES "^[0-9]+$" OR NOT before MATCHES "^[0-9]+$")
      fail("open ${o} median_us values are not whole numbers: before '${before}', after '${after}'")
      continue()
    endif()
    if(after GREATER before)
      fail("m7-after open ${o} summary median_us=${after} is above the m7-before median_us=${before}")
    endif()
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S5-pnvy
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S5")
  file(REMOVE_RECURSE "${WORK_DIR}")

  # (a) The section names an m6 raw file holding 4242421 and an m7 raw file
  # that does not; only the m7 file counts, so 4242421 is reported.
  set(tree "${WORK_DIR}/trace")
  file(MAKE_DIRECTORY "${tree}/docs/measurements")
  file(WRITE "${tree}/docs/measurements.md"
    "# Measurements\n\n"
    "## Baselines, milestone 7\n\n"
    "Raw output: `docs/measurements/m7-baseline-map.txt`; compare\n"
    "`docs/measurements/m6-load.txt`.\n\n"
    "Values: 12 and 4242421.\n")
  file(WRITE "${tree}/docs/measurements/m6-load.txt" "12\n4242421\n")
  file(WRITE "${tree}/docs/measurements/m7-baseline-map.txt" "12\n42424210\n")
  check_m7_traced(untraced "${tree}")
  if(NOT untraced STREQUAL "4242421")
    fail("M7 trace check reported '${untraced}' as untraced, expected exactly 4242421 (held only by an m6 raw file)")
  endif()
  if(NOT untraced_raw STREQUAL "m7-baseline-map.txt")
    fail("M7 trace check read raw files '${untraced_raw}', expected only m7-baseline-map.txt")
  endif()

  # (b) One row's line text starts two lines of its raw file; the other row
  # is correct.
  set(tree "${WORK_DIR}/summary")
  file(MAKE_DIRECTORY "${tree}/docs/measurements")
  file(WRITE "${tree}/docs/measurements.md"
    "# Measurements\n\n"
    "${summary_heading}\n\n"
    "| measurement | value | raw file | line | key |\n"
    "| --- | --- | --- | --- | --- |\n"
    "| loaded-store recovery reopen, after, microseconds | 444 | `m7-after-recovery-large.txt` | `open open_us=` | `open_us` |\n"
    "| warm isFriend median, after, nanoseconds | 55 | `m7-after-warm-lookup.txt` | `warm engine=graphstore kind=isFriend ` | `median_ns` |\n")
  file(WRITE "${tree}/docs/measurements/m7-after-recovery-large.txt"
    "open open_us=333 records_replayed=0\n"
    "recovery confirmed=7 index=ok\n"
    "open open_us=444 records_replayed=12\n")
  file(WRITE "${tree}/docs/measurements/m7-after-warm-lookup.txt"
    "warm engine=graphstore kind=isFriend n=3 min_ns=50 median_ns=55 p99_ns=60 max_ns=60 total_ns=165 data_reads=0 index_reads=0 hash=4\n")
  set(found "")
  check_summary(found "${tree}")
  if(NOT found STREQUAL "row 'loaded-store recovery reopen, after, microseconds': 2 lines of m7-after-recovery-large.txt start 'open open_us=', expected 1")
    fail("Summary row check reported '${found}', expected exactly the reopen row with match count 2")
  endif()

# ---------------------------------------------------------------------------
# M-004-S6-pnvy
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S6")
  file(REMOVE_RECURSE "${WORK_DIR}")

  # Generated README: every raw file linked on its own line except
  # m7-baseline-sqlite.txt; a generated-block link to it does not count.
  set(tree "${WORK_DIR}/readme")
  file(MAKE_DIRECTORY "${tree}/docs/measurements")
  set(numbers "")
  foreach(name IN LISTS m6_files m7_files)
    file(WRITE "${tree}/docs/measurements/${name}" "x\n")
    if(NOT name STREQUAL "m7-baseline-sqlite.txt")
      string(APPEND numbers "- raw output: [docs/measurements/${name}](docs/measurements/${name})\n")
    endif()
  endforeach()
  file(WRITE "${tree}/README.md"
    "# T\n\n## Numbers\n\n"
    "<!-- BEGIN generated by tools/docs/readme_numbers.sh, do not edit by hand -->\n"
    "| a | [m7-baseline-sqlite.txt](docs/measurements/m7-baseline-sqlite.txt) |\n"
    "<!-- END generated by tools/docs/readme_numbers.sh -->\n\n"
    "${numbers}\n"
    "## Roadmap\n\n7. Performance pass (done): see [docs/measurements.md](docs/measurements.md).\n")
  check_numbers_links(missing "${tree}")
  if(NOT missing STREQUAL "m7-baseline-sqlite.txt")
    fail("link check on the generated README reported '${missing}', expected exactly m7-baseline-sqlite.txt")
  endif()

  # Generated tools/bench/README.md: a full layout section and one line
  # naming SQLite3.
  set(bench_readme "${WORK_DIR}/bench/README.md")
  file(WRITE "${bench_readme}"
    "# tools/bench\n\n"
    "## Layout for M8\n\n"
    "- m7_suite.sh runs graphstore_warm_lookup and graphstore_open_time.\n"
    "- The baseline links SQLite3 from the system.\n"
    "- tools/baseline builds only with GRAPHSTORE_BASELINES=ON.\n")
  check_bench_readme(hits "${bench_readme}")
  if(NOT hits STREQUAL "- The baseline links SQLite3 from the system.")
    fail("bench README check on the generated copy reported lines '${hits}', expected exactly the one line naming SQLite3")
  endif()
  if(NOT hits_layout STREQUAL "")
    fail("bench README check on the generated copy reported layout problems: ${hits_layout}")
  endif()

  # The real README.md.
  check_numbers_links(missing "${SOURCE_DIR}")
  foreach(name IN LISTS missing)
    fail("README.md '## Numbers' has no line linking docs/measurements/${name} outside the generated block")
  endforeach()
  read_doc_in(readme "${SOURCE_DIR}" "README.md")
  section(roadmap "${readme}" "## Roadmap")
  if(NOT roadmap MATCHES "\n7\\. [^\n]*\\(done\\)")
    fail("README.md '## Roadmap' holds no '7. ... (done)' item")
  endif()

  # The real tools/bench/README.md.
  check_bench_readme(hits "${SOURCE_DIR}/tools/bench/README.md")
  foreach(l IN LISTS hits)
    fail("tools/bench/README.md line names sqlite3: ${l}")
  endforeach()
  foreach(msg IN LISTS hits_layout)
    fail("tools/bench/README.md: ${msg}")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S7-pnvy
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S7")
  file(REMOVE_RECURSE "${WORK_DIR}")
  file(READ "${SOURCE_DIR}/${measurements}" doc)
  drop_section(doc "${doc}" "${summary_heading}")
  set(tree "${WORK_DIR}/tree")
  copy_tree("${tree}" "${doc}" "*.txt")
  set(generator "${SOURCE_DIR}/tools/docs/readme_numbers.sh")

  execute_process(COMMAND sh "${generator}" "${tree}"
    OUTPUT_QUIET ERROR_VARIABLE err RESULT_VARIABLE rc)
  if(NOT rc EQUAL 1)
    fail("readme_numbers.sh on a tree without '${summary_heading}' exited ${rc}, expected 1")
  endif()
  if(NOT err MATCHES "(^|\n)[^\n]*Summary, milestone 7")
    fail("readme_numbers.sh stderr names no 'Summary, milestone 7' section: '${err}'")
  endif()

  file(SHA256 "${tree}/README.md" before_sha)
  execute_process(COMMAND sh "${generator}" --write "${tree}"
    OUTPUT_QUIET ERROR_VARIABLE err RESULT_VARIABLE rc)
  file(SHA256 "${tree}/README.md" after_sha)
  if(NOT rc EQUAL 1)
    fail("readme_numbers.sh --write on a tree without '${summary_heading}' exited ${rc}, expected 1")
  endif()
  if(NOT err MATCHES "(^|\n)[^\n]*Summary, milestone 7")
    fail("readme_numbers.sh --write stderr names no 'Summary, milestone 7' section: '${err}'")
  endif()
  if(NOT after_sha STREQUAL before_sha)
    fail("readme_numbers.sh --write changed README.md on a tree without '${summary_heading}'")
  endif()

# ---------------------------------------------------------------------------
# M-004-S8-pnvy (the D4 README checks read milestone 7)
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S8")
  file(REMOVE_RECURSE "${WORK_DIR}")
  set(readme_tests "${SOURCE_DIR}/tests/docs_readme")
  file(READ "${SOURCE_DIR}/${measurements}" doc)

  # (i) No milestone 6 summary and no m6 raw files: both D4 checks pass.
  drop_section(doc_no6 "${doc}" "## Summary, milestone 6")
  set(tree "${WORK_DIR}/no-m6")
  copy_tree("${tree}" "${doc_no6}" "m7-*.txt")
  execute_process(COMMAND "${CMAKE_COMMAND}" -DSOURCE_DIR=${tree}
      -DWORK_DIR=${WORK_DIR}/no-m6-d4 -P "${readme_tests}/readme_numbers_test.cmake"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    fail("readme_numbers_test.cmake on a tree with only the milestone 7 summary and m7 raw files exited ${rc}: ${out}${err}")
  endif()
  execute_process(COMMAND "${CMAKE_COMMAND}" -DSOURCE_DIR=${tree}
      -DWORK_DIR=${WORK_DIR}/no-m6-d4-write -P "${readme_tests}/readme_numbers_write_test.cmake"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    fail("readme_numbers_write_test.cmake on a tree with only the milestone 7 summary and m7 raw files exited ${rc}: ${out}${err}")
  endif()

  # (ii) No milestone 7 summary, everything else kept: both D4 checks fail,
  # the trace check naming milestone 7.
  drop_section(doc_no7 "${doc}" "${summary_heading}")
  set(tree "${WORK_DIR}/no-m7")
  copy_tree("${tree}" "${doc_no7}" "*.txt")
  execute_process(COMMAND "${CMAKE_COMMAND}" -DSOURCE_DIR=${tree}
      -DWORK_DIR=${WORK_DIR}/no-m7-d4 -P "${readme_tests}/readme_numbers_test.cmake"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
  if(rc EQUAL 0)
    fail("readme_numbers_test.cmake passed on a tree without '${summary_heading}'")
  elseif(NOT "${out}${err}" MATCHES "milestone 7")
    fail("readme_numbers_test.cmake on a tree without '${summary_heading}' failed without naming milestone 7: ${out}${err}")
  endif()
  execute_process(COMMAND "${CMAKE_COMMAND}" -DSOURCE_DIR=${tree}
      -DWORK_DIR=${WORK_DIR}/no-m7-d4-write -P "${readme_tests}/readme_numbers_write_test.cmake"
    OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE rc)
  if(rc EQUAL 0)
    fail("readme_numbers_write_test.cmake passed on a tree without '${summary_heading}'")
  endif()

else()
  message(FATAL_ERROR "m7_docs_test: unknown SCENARIO '${SCENARIO}'")
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "m7_docs_test [${SCENARIO}]: ${failures} failure(s)")
endif()
message(STATUS "m7_docs_test [${SCENARIO}]: passed")
