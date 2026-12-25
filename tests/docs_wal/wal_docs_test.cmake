# cmake -P script behind the M_004_*_rzxd_* ctest tests (milestone 3 docs).
#   -DSOURCE_DIR=<repo root>
#   -DSCENARIO=<S1|S2|S3|S4|S6>
#   -DWORK_DIR=<scratch dir>   (S6 only)
# Scenarios:
#   M-004-S1-rzxd   study guide part 3 starts with its title and has 4 parts,
#                   each with the five sections, 5 answered interview
#                   questions and 3 exercises with a Check line.
#   M-004-S2-rzxd   every Check command builds with -j2 and runs ctest -R on a
#                   milestone 3 suite or tests/crash test, or
#                   graphstore_storage_tests --gtest_filter on such a suite.
#   M-004-S3-rzxd   README links docs/measurements.md and part 3, and every
#                   number of two or more digits in docs/measurements.md
#                   appears as a whole number in a raw file it names.
#   M-004-S4-rzxd   README Limits, Persistence and Roadmap state milestone 3.
#   M-004-S6-rzxd   the S3 trace check on a generated tree reports exactly
#                   4097 as untraced.

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR SCENARIO)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "wal_docs_test: -D${var}=... is required")
  endif()
endforeach()

set(failures 0)
set(guide3 "docs/study-guide/03-wal-recovery.md")
set(measurements "docs/measurements.md")
# Milestone 3 suites (PD-021).
set(suites AtomicSave RaggedFileOpen StoreContents WriteAheadLog LogBeforeData
           SlotEdits Recovery DurableStore DurableCrash DurableProperty
           DurableNetwork)

macro(fail detail)
  message(SEND_ERROR "wal_docs_test [${SCENARIO}]: ${detail}")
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

# Sets <out> to the text after the first line equal to <heading> up to the next
# heading of level <= <level> (2 or 3); "" when the heading is absent.
function(section out text heading level)
  string(FIND "${text}" "\n${heading}\n" pos)
  if(pos EQUAL -1)
    set(${out} "" PARENT_SCOPE)
    return()
  endif()
  string(LENGTH "\n${heading}" hlen)
  math(EXPR start "${pos} + ${hlen}")
  string(SUBSTRING "${text}" ${start} -1 rest)
  string(FIND "${rest}" "\n## " next2)
  set(next ${next2})
  if(level EQUAL 3)
    string(FIND "${rest}" "\n### " next3)
    if(NOT next3 EQUAL -1 AND (next EQUAL -1 OR next3 LESS next))
      set(next ${next3})
    endif()
  endif()
  if(NOT next EQUAL -1)
    string(SUBSTRING "${rest}" 0 ${next} rest)
  endif()
  set(${out} "${rest}" PARENT_SCOPE)
endfunction()

# Lowercases <text>, turns newlines into spaces and collapses runs of spaces.
function(flatten out text)
  string(TOLOWER "${text}" t)
  string(REPLACE "\n" " " t "${t}")
  string(REGEX REPLACE "  +" " " t "${t}")
  set(${out} "${t}" PARENT_SCOPE)
endfunction()

function(count_matches out regex text)
  string(REGEX MATCHALL "${regex}" hits "${text}")
  list(LENGTH hits n)
  set(${out} ${n} PARENT_SCOPE)
endfunction()

# Sets <out> to the whole numbers (maximal digit runs) of <text>.
function(whole_numbers out text)
  string(REGEX MATCHALL "[0-9]+" runs "${text}")
  set(${out} "${runs}" PARENT_SCOPE)
endfunction()

# Sets <out> to the numbers of two or more digits in <root>/docs/measurements.md
# that appear as a whole number in none of the raw files the document names
# under docs/measurements (as docs/measurements/<file> or measurements/<file>).
# Sets <out>_raw to the raw files named that exist.
function(check_traced out root)
  set(untraced "")
  set(raw_found "")
  read_doc_in(doc "${root}" "${measurements}")
  string(REGEX MATCHALL "(docs/)?measurements/[A-Za-z0-9_.-]+" named "${doc}")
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
      whole_numbers(nums "${raw}")
      list(APPEND raw_numbers ${nums})
    endif()
  endforeach()
  list(REMOVE_DUPLICATES raw_numbers)

  whole_numbers(doc_numbers "${doc}")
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
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# Fails unless README.md under <root> has a markdown link to each of ARGN.
function(check_readme_links root)
  read_doc_in(readme "${root}" README.md)
  foreach(link IN LISTS ARGN)
    string(FIND "${readme}" "](${link})" at)
    if(at EQUAL -1)
      fail("README.md has no markdown link to ${link}")
    endif()
  endforeach()
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# ---------------------------------------------------------------------------
# M-004-S1-rzxd
# ---------------------------------------------------------------------------
if(SCENARIO STREQUAL "S1")
  read_doc(doc "${guide3}")
  set(h3s "How it works here" "Why this way" "Alternatives considered"
          "Interview questions" "Exercises")

  if(NOT doc MATCHES "^\n# GraphStore study guide, part 3: write-ahead log and crash recovery\n")
    fail("first line is not '# GraphStore study guide, part 3: write-ahead log "
      "and crash recovery'")
  endif()

  count_matches(nparts "\n## Part [^\n]*" "${doc}")
  if(NOT nparts EQUAL 4)
    fail("${nparts} '## Part' headings, expected 4")
  endif()

  set(rest "${doc}")
  set(index 0)
  while(index LESS 4)
    string(FIND "${rest}" "\n## Part " pos)
    if(pos EQUAL -1)
      break()
    endif()
    math(EXPR index "${index} + 1")
    math(EXPR start "${pos} + 1")
    string(SUBSTRING "${rest}" ${start} -1 rest)
    string(FIND "${rest}" "\n## " next)
    if(next EQUAL -1)
      set(chunk "\n${rest}")
    else()
      string(SUBSTRING "${rest}" 0 ${next} chunk)
      set(chunk "\n${chunk}")
    endif()

    foreach(h IN LISTS h3s)
      count_matches(n "\n### ${h}\n" "${chunk}")
      if(NOT n EQUAL 1)
        fail("part ${index} has ${n} '### ${h}' sections, expected 1")
      endif()
    endforeach()

    section(questions "${chunk}" "### Interview questions" 3)
    count_matches(nq "\n[0-9]+\\. " "${questions}")
    count_matches(na "\n[0-9]+\\. \\*\\*[^*]+\\*\\*[^\n]*\n   +[^ \n]" "${questions}")
    if(NOT nq EQUAL 5)
      fail("part ${index} has ${nq} interview questions, expected 5")
    endif()
    if(NOT na EQUAL 5)
      fail("part ${index} has ${na} bold interview questions followed by an "
        "indented answer, expected 5")
    endif()

    section(exercises "${chunk}" "### Exercises" 3)
    count_matches(ne "\n[0-9]+\\. " "${exercises}")
    count_matches(nc "\\*\\*Check:\\*\\*" "${exercises}")
    if(NOT ne EQUAL 3)
      fail("part ${index} has ${ne} exercises, expected 3")
    endif()
    if(NOT nc EQUAL 3)
      fail("part ${index} has ${nc} '**Check:**' lines, expected 3")
    endif()
  endwhile()
  if(NOT index EQUAL 4)
    fail("walked ${index} parts, expected 4")
  endif()

# ---------------------------------------------------------------------------
# M-004-S2-rzxd
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S2")
  read_doc(doc "${guide3}")

  # Full ctest names of the tests/crash tests.
  set(crash_names "")
  set(crash_lists "${SOURCE_DIR}/tests/crash/CMakeLists.txt")
  if(EXISTS "${crash_lists}")
    file(READ "${crash_lists}" body)
    string(REGEX MATCHALL "graphstore_crash_test\\(M_003_S[0-9]+_rzxd_[A-Za-z0-9_]+"
      defs "${body}")
    foreach(d IN LISTS defs)
      string(REGEX REPLACE "^graphstore_crash_test\\(" "" name "${d}")
      list(APPEND crash_names "${name}")
    endforeach()
  else()
    fail("tests/crash/CMakeLists.txt does not exist")
  endif()

  string(REGEX MATCHALL "\\*\\*Check:\\*\\*[^\n]*" checks "${doc}")
  list(LENGTH checks nchecks)
  if(nchecks EQUAL 0)
    fail("${guide3} holds no '**Check:**' line")
  endif()

  set(prefix "cmake --build build -j2 && ")
  foreach(line IN LISTS checks)
    if(NOT line MATCHES "`([^`]+)`")
      fail("Check line has no backticked command: ${line}")
      continue()
    endif()
    set(cmd "${CMAKE_MATCH_1}")

    string(FIND "${cmd}" "${prefix}" at)
    if(NOT at EQUAL 0)
      fail("Check does not start with '${prefix}': ${cmd}")
      continue()
    endif()

    if(cmd MATCHES "^cmake --build build -j2 && ctest --test-dir build -R ([^ '\"]+) --output-on-failure$")
      set(pattern "${CMAKE_MATCH_1}")
      list(FIND suites "${pattern}" s_at)
      list(FIND crash_names "${pattern}" c_at)
      if(s_at EQUAL -1 AND c_at EQUAL -1)
        fail("Check runs ctest -R ${pattern}, which is neither a milestone 3 "
          "suite (${suites}) nor a tests/crash test (${crash_names}): ${cmd}")
      endif()
    elseif(cmd MATCHES "^cmake --build build -j2 && build/tests/storage/graphstore_storage_tests --gtest_filter=('([A-Za-z0-9_]+)\\.\\*'|([A-Za-z0-9_]+)\\.\\*)$")
      set(suite "${CMAKE_MATCH_2}${CMAKE_MATCH_3}")
      list(FIND suites "${suite}" s_at)
      if(s_at EQUAL -1)
        fail("Check filters on ${suite}, which is not a milestone 3 suite "
          "(${suites}): ${cmd}")
      endif()
    else()
      fail("Check runs neither 'ctest --test-dir build -R <name> "
        "--output-on-failure' nor 'build/tests/storage/graphstore_storage_tests "
        "--gtest_filter=<Suite>.*': ${cmd}")
    endif()
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S3-rzxd
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S3")
  check_readme_links("${SOURCE_DIR}" "${measurements}" "${guide3}")
  check_traced(untraced "${SOURCE_DIR}")
  if(untraced_raw STREQUAL "")
    fail("${measurements} names no existing raw file under docs/measurements")
  endif()
  foreach(num IN LISTS untraced)
    fail("${measurements} states ${num}, which no named raw file "
      "(${untraced_raw}) holds as a whole number")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S4-rzxd
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S4")
  read_doc(readme README.md)

  section(limits "${readme}" "## Limits" 2)
  if(limits STREQUAL "")
    fail("README.md has no '## Limits' section")
  endif()
  flatten(limits_flat "${limits}")
  if(limits_flat MATCHES "is not crash-safe")
    fail("README.md Limits still says a store save is not crash-safe")
  endif()
  # The four not-included lines: every word of each stays on one line.
  string(TOLOWER "${limits}" limits_low)
  string(REGEX MATCHALL "[^\n]+" limit_lines "${limits_low}")
  foreach(item "networking|no networking" "query language|no query language"
               "replication|no replication"
               "multi-step transactions|no multi-step transactions")
    string(REPLACE "|" ";" item "${item}")
    list(GET item 0 label)
    list(GET item 1 phrase)
    string(REPLACE " " ";" words "${phrase}")
    set(hit FALSE)
    foreach(l IN LISTS limit_lines)
      set(all TRUE)
      foreach(w IN LISTS words)
        if(NOT l MATCHES "(^|[^a-z0-9-])${w}([^a-z0-9-]|$)")
          set(all FALSE)
        endif()
      endforeach()
      if(all)
        set(hit TRUE)
      endif()
    endforeach()
    if(NOT hit)
      fail("README.md Limits lacks the not-included line '${phrase}' (${label})")
    endif()
  endforeach()

  section(persistence "${readme}" "## Persistence" 2)
  if(persistence STREQUAL "")
    fail("README.md has no '## Persistence' section")
  endif()
  flatten(persistence_flat "${persistence}")
  foreach(term "write-ahead log" "kill -9")
    string(FIND "${persistence_flat}" "${term}" at)
    if(at EQUAL -1)
      fail("README.md Persistence lacks '${term}'")
    endif()
  endforeach()

  section(roadmap "${readme}" "## Roadmap" 2)
  if(roadmap STREQUAL "")
    fail("README.md has no '## Roadmap' section")
  endif()
  if(NOT roadmap MATCHES "\n3\\. [^\n]*\\(done\\)")
    fail("README.md Roadmap does not mark milestone 3 done ('3. ... (done)')")
  endif()

# ---------------------------------------------------------------------------
# M-004-S6-rzxd
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S6")
  if(NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "wal_docs_test [S6]: -DWORK_DIR=... is required")
  endif()
  file(REMOVE_RECURSE "${WORK_DIR}")
  file(MAKE_DIRECTORY "${WORK_DIR}/docs/measurements")
  file(WRITE "${WORK_DIR}/README.md"
    "# Tree\n\n"
    "- [Measurements](docs/measurements.md)\n"
    "- [Study guide, part 3](docs/study-guide/03-wal-recovery.md)\n")
  file(WRITE "${WORK_DIR}/docs/measurements.md"
    "# Measurements\n\n"
    "Raw output: docs/measurements/raw.txt\n\n"
    "Values: 9, 12 and 4097.\n")
  file(WRITE "${WORK_DIR}/docs/measurements/raw.txt"
    "12\n40970\n")

  check_traced(untraced "${WORK_DIR}")
  if(NOT untraced STREQUAL "4097")
    fail("check_traced reported '${untraced}' as untraced, expected exactly 4097")
  endif()
  if(NOT untraced_raw STREQUAL "raw.txt")
    fail("check_traced read raw files '${untraced_raw}', expected raw.txt")
  endif()

else()
  message(FATAL_ERROR "wal_docs_test: unknown SCENARIO '${SCENARIO}'")
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "wal_docs_test [${SCENARIO}]: ${failures} failure(s)")
endif()
message(STATUS "wal_docs_test [${SCENARIO}]: passed")
