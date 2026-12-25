# cmake -P script behind the M_004_*_jjoa_bplx_* ctest tests (milestone 4 docs).
#   -DSOURCE_DIR=<repo root>
#   -DSCENARIO=<S1|S2|S3|S4|S5|S6|S7_locked>
#   -DWORK_DIR=<scratch dir>   (S5 only)
# Scenarios:
#   M-004-S1-jjoa   study guide part 4 starts with its title and has 4 parts,
#                   each with the five sections, 5 answered interview
#                   questions and 3 exercises with a Check line.
#   M-004-S2-jjoa   every part 4 Check command builds with -j2 and runs
#                   ctest -R on a milestone 4 suite or tests/index_tools test,
#                   or graphstore_storage_tests --gtest_filter on such a suite.
#   M-004-S3-jjoa   README links part 4 and docs/measurements.md, marks
#                   milestone 4 done, and Persistence and Limits state the
#                   index file, its rebuild, unmerged leaves and the height cap.
#   M-004-S4-jjoa   docs/measurements.md names the three milestone 4 raw files,
#                   which exist with the runs the spec gives.
#   M-004-S5-jjoa   the part 4 checker on a generated guide reports exactly the
#                   missing third Check line and the -j4 first Check.
#   M-004-S6-jjoa   no tracked file holds the proofs directory path.
#   M-004-S7-jjoa   (S7_locked) the locked docs test files hold their
#                   committed bytes.
# The section, flatten and count helpers are copied from
# tests/docs_wal/wal_docs_test.cmake, which is locked and so not included.

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR SCENARIO)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "index_docs_test: -D${var}=... is required")
  endif()
endforeach()

set(failures 0)
set(guide4 "docs/study-guide/04-btree-index.md")
set(measurements "docs/measurements.md")
set(guide4_title "# GraphStore study guide, part 4: B+ tree index")
# Milestone 4 suites.
set(suites BTree BTreeProperty IndexPageAddress IndexRecovery IndexStore
           IndexCrash IndexLifecycle IndexLookup)

macro(fail detail)
  message(SEND_ERROR "index_docs_test [${SCENARIO}]: ${detail}")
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

# Sets <out> to the full ctest names defined in tests/index_tools/CMakeLists.txt
# under <root>; "" and a failure when that file is missing.
function(index_tools_names out root)
  set(names "")
  set(lists "${root}/tests/index_tools/CMakeLists.txt")
  if(EXISTS "${lists}")
    file(READ "${lists}" body)
    string(REGEX MATCHALL
      "(graphstore_index_tools_test\\(|add_test\\(NAME )M_[0-9]+_S[0-9]+_[a-z]+_[A-Za-z0-9_]+"
      defs "${body}")
    foreach(d IN LISTS defs)
      string(REGEX REPLACE "^(graphstore_index_tools_test\\(|add_test\\(NAME )" ""
        name "${d}")
      list(APPEND names "${name}")
    endforeach()
    list(REMOVE_DUPLICATES names)
  else()
    fail("tests/index_tools/CMakeLists.txt does not exist")
  endif()
  set(${out} "${names}" PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# The part 4 checker. Appends one message per structural problem of guide
# text <doc> (read with read_doc_in) to the list <out>.
function(check_guide_structure out doc)
  set(msgs "")
  set(h3s "How it works here" "Why this way" "Alternatives considered"
          "Interview questions" "Exercises")

  string(FIND "${doc}" "\n${guide4_title}\n" title_at)
  if(NOT title_at EQUAL 0)
    list(APPEND msgs "first line is not '${guide4_title}'")
  endif()

  count_matches(nparts "\n## Part [^\n]*" "${doc}")
  if(NOT nparts EQUAL 4)
    list(APPEND msgs "${nparts} '## Part' headings, expected 4")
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
        list(APPEND msgs "part ${index} has ${n} '### ${h}' sections, expected 1")
      endif()
    endforeach()

    section(questions "${chunk}" "### Interview questions" 3)
    count_matches(nq "\n[0-9]+\\. " "${questions}")
    count_matches(na "\n[0-9]+\\. \\*\\*[^*]+\\*\\*[^\n]*\n   +[^ \n]" "${questions}")
    if(NOT nq EQUAL 5)
      list(APPEND msgs "part ${index} has ${nq} interview questions, expected 5")
    endif()
    if(NOT na EQUAL 5)
      list(APPEND msgs "part ${index} has ${na} bold interview questions followed by an indented answer, expected 5")
    endif()

    section(exercises "${chunk}" "### Exercises" 3)
    count_matches(ne "\n[0-9]+\\. " "${exercises}")
    count_matches(nc "\\*\\*Check:\\*\\*" "${exercises}")
    if(NOT ne EQUAL 3)
      list(APPEND msgs "part ${index} has ${ne} exercises, expected 3")
    endif()
    if(NOT nc EQUAL 3)
      list(APPEND msgs "part ${index} has ${nc} '**Check:**' lines, expected 3")
    endif()
  endwhile()
  if(NOT index EQUAL 4)
    list(APPEND msgs "walked ${index} parts, expected 4")
  endif()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
endfunction()

# The part 4 Check checker. Appends one message per Check line of <doc> that
# does not build with -j2 and run a milestone 4 suite or one of the
# tests/index_tools tests in ARGN.
function(check_guide_checks out doc)
  set(msgs "")
  set(tool_names ${ARGN})
  list(JOIN suites ", " suites_txt)
  list(JOIN tool_names ", " tools_txt)
  string(REGEX MATCHALL "\\*\\*Check:\\*\\*[^\n]*" checks "${doc}")
  list(LENGTH checks nchecks)
  if(nchecks EQUAL 0)
    list(APPEND msgs "the guide holds no '**Check:**' line")
  endif()

  set(prefix "cmake --build build -j2 && ")
  foreach(line IN LISTS checks)
    if(NOT line MATCHES "`([^`]+)`")
      list(APPEND msgs "Check line has no backticked command: ${line}")
      continue()
    endif()
    set(cmd "${CMAKE_MATCH_1}")

    string(FIND "${cmd}" "${prefix}" at)
    if(NOT at EQUAL 0)
      list(APPEND msgs "Check does not start with '${prefix}': ${cmd}")
      continue()
    endif()

    if(cmd MATCHES "^cmake --build build -j2 && ctest --test-dir build -R ([^ '\"]+) --output-on-failure$")
      set(pattern "${CMAKE_MATCH_1}")
      list(FIND suites "${pattern}" s_at)
      list(FIND tool_names "${pattern}" t_at)
      if(s_at EQUAL -1 AND t_at EQUAL -1)
        list(APPEND msgs "Check runs ctest -R ${pattern}, which is neither a milestone 4 suite (${suites_txt}) nor a tests/index_tools test (${tools_txt}): ${cmd}")
      endif()
    elseif(cmd MATCHES "^cmake --build build -j2 && build/tests/storage/graphstore_storage_tests --gtest_filter=('([A-Za-z0-9_]+)\\.\\*'|([A-Za-z0-9_]+)\\.\\*)$")
      set(suite "${CMAKE_MATCH_2}${CMAKE_MATCH_3}")
      list(FIND suites "${suite}" s_at)
      if(s_at EQUAL -1)
        list(APPEND msgs "Check filters on ${suite}, which is not a milestone 4 suite (${suites_txt}): ${cmd}")
      endif()
    else()
      list(APPEND msgs "Check runs neither 'ctest --test-dir build -R <name> --output-on-failure' nor 'build/tests/storage/graphstore_storage_tests --gtest_filter=<Suite>.*': ${cmd}")
    endif()
  endforeach()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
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

# Reads docs/measurements/<name> into <var> (no leading newline, ';' as ',')
# and fails unless its first line starts with '<args_head>' and ends with
# '<args_tail>'. A missing file is a failure and yields "".
function(read_raw var name args_head args_tail)
  set(path "${SOURCE_DIR}/docs/measurements/${name}")
  set(raw "")
  if(EXISTS "${path}" AND NOT IS_DIRECTORY "${path}")
    file(READ "${path}" raw)
    string(REPLACE ";" "," raw "${raw}")
    string(FIND "${raw}" "\n" eol)
    if(eol EQUAL -1)
      set(first "${raw}")
    else()
      string(SUBSTRING "${raw}" 0 ${eol} first)
    endif()
    string(FIND "${first}" "args ${args_head} " head_at)
    string(LENGTH "${first}" flen)
    string(LENGTH " ${args_tail}" tlen)
    set(tail_ok FALSE)
    if(flen GREATER tlen)
      math(EXPR tstart "${flen} - ${tlen}")
      string(SUBSTRING "${first}" ${tstart} -1 ftail)
      if(ftail STREQUAL " ${args_tail}")
        set(tail_ok TRUE)
      endif()
    endif()
    if(NOT head_at EQUAL 0 OR NOT tail_ok)
      fail("docs/measurements/${name} first line is not 'args ${args_head} <dir> ${args_tail}': ${first}")
    endif()
  else()
    fail("docs/measurements/${name} does not exist")
  endif()
  set(${var} "${raw}" PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# ---------------------------------------------------------------------------
# M-004-S1-jjoa
# ---------------------------------------------------------------------------
if(SCENARIO STREQUAL "S1")
  read_doc(doc "${guide4}")
  set(found "")
  check_guide_structure(found "${doc}")
  foreach(msg IN LISTS found)
    fail("${guide4}: ${msg}")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S2-jjoa
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S2")
  read_doc(doc "${guide4}")
  index_tools_names(tool_names "${SOURCE_DIR}")
  set(found "")
  check_guide_checks(found "${doc}" ${tool_names})
  foreach(msg IN LISTS found)
    fail("${guide4}: ${msg}")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S3-jjoa
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S3")
  check_readme_links("${SOURCE_DIR}" "${guide4}" "${measurements}")
  read_doc(readme README.md)

  section(roadmap "${readme}" "## Roadmap" 2)
  if(roadmap STREQUAL "")
    fail("README.md has no '## Roadmap' section")
  endif()
  if(NOT roadmap MATCHES "\n4\\. [^\n]*\\(done\\)")
    fail("README.md Roadmap does not mark milestone 4 done ('4. ... (done)')")
  endif()

  section(persistence "${readme}" "## Persistence" 2)
  if(persistence STREQUAL "")
    fail("README.md has no '## Persistence' section")
  endif()
  flatten(persistence_flat "${persistence}")
  string(FIND "${persistence_flat}" ".idx" idx_at)
  if(idx_at EQUAL -1)
    fail("README.md Persistence does not name the .idx index file")
  endif()
  if(NOT persistence_flat MATCHES "rebuil(t|d|ds|ding)([^a-z]|$)")
    fail("README.md Persistence does not say the index is rebuilt")
  endif()

  section(limits "${readme}" "## Limits" 2)
  if(limits STREQUAL "")
    fail("README.md has no '## Limits' section")
  endif()
  flatten(limits_flat "${limits}")
  if(NOT limits_flat MATCHES "never[ -]merged")
    fail("README.md Limits does not say index leaves are never merged")
  endif()
  if(NOT limits_flat MATCHES "lea(f|ves)")
    fail("README.md Limits does not name the index leaves")
  endif()
  string(FIND "${limits_flat}" "height" height_at)
  string(FIND "${limits_flat}" "kmaxindexheight" cap_at)
  if(height_at EQUAL -1 OR cap_at EQUAL -1)
    fail("README.md Limits does not name the index height cap kMaxIndexHeight")
  endif()

# ---------------------------------------------------------------------------
# M-004-S4-jjoa
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S4")
  read_doc(doc "${measurements}")
  foreach(name m4-lookup-time.txt m4-kill9-loop.txt m4-recovery-time.txt)
    string(FIND "${doc}" "measurements/${name}" at)
    if(at EQUAL -1)
      fail("${measurements} does not name docs/measurements/${name}")
    endif()
  endforeach()
  foreach(heading "## Lookup time" "## kill -9 loop, milestone 4"
                  "## Recovery time, milestone 4")
    string(FIND "${doc}" "\n${heading}\n" at)
    if(at EQUAL -1)
      fail("${measurements} has no '${heading}' section")
    endif()
  endforeach()

  # Lookup times: 6 lookup lines (3 kinds x index and scan) and 3 agree lines.
  read_raw(lookup m4-lookup-time.txt
    "build-release/tools/lookup/graphstore_lookup" "100000 500000 1000 20261225")
  string(REGEX MATCHALL "[^\n]+" lookup_lines "${lookup}")
  set(nlookup 0)
  set(nagree 0)
  foreach(l IN LISTS lookup_lines)
    if(l MATCHES "^lookup ")
      math(EXPR nlookup "${nlookup} + 1")
    elseif(l MATCHES "^agree ")
      math(EXPR nagree "${nagree} + 1")
    endif()
  endforeach()
  if(NOT nlookup EQUAL 6)
    fail("m4-lookup-time.txt holds ${nlookup} lookup lines, expected 6")
  endif()
  if(NOT nagree EQUAL 3)
    fail("m4-lookup-time.txt holds ${nagree} agree lines, expected 3")
  endif()
  foreach(kind findUser friendsOf isFriend)
    foreach(path index scan)
      count_matches(n "(^|\n)lookup kind=${kind} path=${path} n=1000 [^\n]*" "${lookup}")
      if(NOT n EQUAL 1)
        fail("m4-lookup-time.txt holds ${n} 'lookup kind=${kind} path=${path} n=1000' lines, expected 1")
      endif()
    endforeach()
    count_matches(n "(^|\n)agree kind=${kind} equal=1(\n|$)" "${lookup}")
    if(NOT n EQUAL 1)
      fail("m4-lookup-time.txt holds ${n} 'agree kind=${kind} equal=1' lines, expected 1")
    endif()
  endforeach()
  count_matches(n "(^|\n)loaded users=100000 friendships=500000 [^\n]*" "${lookup}")
  if(NOT n EQUAL 1)
    fail("m4-lookup-time.txt holds ${n} 'loaded users=100000 friendships=500000' lines, expected 1")
  endif()

  # kill -9 loop: 100 round lines, each checking the index, and one SUMMARY.
  read_raw(kill9 m4-kill9-loop.txt
    "build-release/tools/crash/graphstore_crash" "100 20261225 64")
  string(REGEX MATCHALL "[^\n]+" kill9_lines "${kill9}")
  set(nround 0)
  set(nround_ok 0)
  set(summary "")
  set(nsummary 0)
  foreach(l IN LISTS kill9_lines)
    if(l MATCHES "^round ")
      math(EXPR nround "${nround} + 1")
      if(l MATCHES "^round [0-9]+/100 .* index=ok( index_rebuilt=[01])?$")
        math(EXPR nround_ok "${nround_ok} + 1")
      else()
        fail("m4-kill9-loop.txt round line does not end with index=ok: ${l}")
      endif()
    elseif(l MATCHES "^SUMMARY ")
      math(EXPR nsummary "${nsummary} + 1")
      set(summary "${l}")
    endif()
  endforeach()
  if(NOT nround EQUAL 100)
    fail("m4-kill9-loop.txt holds ${nround} round lines, expected 100")
  endif()
  if(NOT nround_ok EQUAL 100)
    fail("m4-kill9-loop.txt holds ${nround_ok} round lines with index=ok, expected 100")
  endif()
  if(NOT nsummary EQUAL 1 OR NOT summary MATCHES "^SUMMARY rounds=100 ")
    fail("m4-kill9-loop.txt does not hold exactly one 'SUMMARY rounds=100' line")
  else()
    section(k9 "${doc}" "## kill -9 loop, milestone 4" 2)
    string(FIND "${k9}" "${summary}" sum_at)
    if(sum_at EQUAL -1)
      fail("${measurements} '## kill -9 loop, milestone 4' does not quote the SUMMARY line verbatim: ${summary}")
    endif()
  endif()

  # Recovery time: only the run arguments are pinned here.
  read_raw(recovery m4-recovery-time.txt
    "build-release/tools/crash/graphstore_crash" "4096 5")

# ---------------------------------------------------------------------------
# M-004-S5-jjoa
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S5")
  if(NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "index_docs_test [S5]: -DWORK_DIR=... is required")
  endif()
  file(REMOVE_RECURSE "${WORK_DIR}")
  file(MAKE_DIRECTORY "${WORK_DIR}/docs/study-guide")

  # A guide that passes both checkers, then the two defects: the first Check
  # (part 1, exercise 1) builds with -j4 and the third exercise (part 1,
  # exercise 3) has no Check line.
  set(good "cmake --build build -j2 && ctest --test-dir build -R BTree --output-on-failure")
  set(text "${guide4_title}\n\nIntro.\n")
  foreach(p 1 2 3 4)
    string(APPEND text "\n## Part ${p}: Topic ${p}\n\n"
      "### How it works here\n\nText.\n\n"
      "### Why this way\n\nText.\n\n"
      "### Alternatives considered\n\nText.\n\n"
      "### Interview questions\n\n")
    foreach(q 1 2 3 4 5)
      string(APPEND text "${q}. **Question ${q}?**\n   Answer ${q}.\n")
    endforeach()
    string(APPEND text "\n### Exercises\n\n")
    foreach(e 1 2 3)
      set(cmd "${good}")
      if(p EQUAL 1 AND e EQUAL 1)
        set(cmd "cmake --build build -j4 && ctest --test-dir build -R BTree --output-on-failure")
      endif()
      string(APPEND text "${e}. **Goal:** exercise ${e}.\n")
      if(NOT (p EQUAL 1 AND e EQUAL 3))
        string(APPEND text "   **Check:** `${cmd}`\n")
      endif()
    endforeach()
  endforeach()
  file(WRITE "${WORK_DIR}/${guide4}" "${text}")

  read_doc_in(gen "${WORK_DIR}" "${guide4}")
  set(found "")
  check_guide_structure(found "${gen}")
  check_guide_checks(found "${gen}")
  list(LENGTH found nfound)
  if(NOT nfound EQUAL 2)
    fail("checker reported ${nfound} failures, expected exactly 2: ${found}")
  else()
    list(GET found 0 first)
    list(GET found 1 second)
    if(NOT first STREQUAL "part 1 has 2 '**Check:**' lines, expected 3")
      fail("first reported failure is not the missing third Check line: ${first}")
    endif()
    if(NOT second MATCHES "^Check does not start with 'cmake --build build -j2 && ': cmake --build build -j4 ")
      fail("second reported failure is not the -j4 first Check: ${second}")
    endif()
  endif()

# ---------------------------------------------------------------------------
# M-004-S6-jjoa
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S6")
  # Built from two strings so this file never holds the path it searches for.
  set(proofs_path "/Users/habtewoldfirew")
  string(APPEND proofs_path "/code/cos/proofs")
  find_program(GIT_EXE git)
  if(NOT GIT_EXE)
    fail("git not found")
  else()
    execute_process(COMMAND "${GIT_EXE}" -C "${SOURCE_DIR}" rev-parse --is-inside-work-tree
      RESULT_VARIABLE rc OUTPUT_VARIABLE inside ERROR_QUIET
      OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT rc EQUAL 0 OR NOT inside STREQUAL "true")
      fail("${SOURCE_DIR} is not a git checkout")
    else()
      execute_process(COMMAND "${GIT_EXE}" -C "${SOURCE_DIR}" grep -n -F -e "${proofs_path}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE hits ERROR_VARIABLE err)
      if(rc EQUAL 0)
        string(REPLACE ";" "," hits "${hits}")
        string(REGEX MATCHALL "[^\n]+" hit_lines "${hits}")
        foreach(h IN LISTS hit_lines)
          string(REGEX REPLACE ":[0-9]+:.*$" "" file "${h}")
          fail("tracked file ${file} holds the proofs directory path: ${h}")
        endforeach()
      elseif(NOT rc EQUAL 1)
        fail("git grep exited ${rc}: ${err}")
      endif()
    endif()
  endif()

# ---------------------------------------------------------------------------
# M-004-S7-jjoa (locked files keep their committed bytes)
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S7_locked")
  foreach(pair
      "tests/docs/CMakeLists.txt|db570d80d40061daf2feb0db271317b681e04c763960dfe5b16ffe173a11ebe8"
      "tests/docs/storage_docs_test.cmake|08750185533fd74e2ce45ecd214c6ebaa40511ad121750beeea4bfdb5b7a7462"
      "tests/docs_wal/CMakeLists.txt|cc82a765a42a7d16739a61689e2923cef367bb24c7d675fe985acae64aa9fbc2"
      "tests/docs_wal/wal_docs_test.cmake|583a53d8100ee0f641c22f8eac4c9cf237c5ec8b10f64b2e4ea67b6c30fcf778")
    string(REPLACE "|" ";" pair "${pair}")
    list(GET pair 0 rel)
    list(GET pair 1 want)
    if(EXISTS "${SOURCE_DIR}/${rel}")
      file(SHA256 "${SOURCE_DIR}/${rel}" got)
      if(NOT got STREQUAL want)
        fail("locked file ${rel} was edited (sha256 ${got})")
      endif()
    else()
      fail("locked file ${rel} does not exist")
    endif()
  endforeach()

else()
  message(FATAL_ERROR "index_docs_test: unknown SCENARIO '${SCENARIO}'")
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "index_docs_test [${SCENARIO}]: ${failures} failure(s)")
endif()
message(STATUS "index_docs_test [${SCENARIO}]: passed")
