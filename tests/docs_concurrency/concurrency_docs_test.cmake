# cmake -P script behind the M-004-*-dsru ctest tests (milestone 5 docs).
#   -DSOURCE_DIR=<repo root>
#   -DSCENARIO=<S1|S2|S3|S4|S5|S6|S7_locked>
#   -DWORK_DIR=<scratch dir>   (S6 only)
# Scenarios:
#   M-004-S1-dsru   study guide part 5 starts with its title and has 3 parts,
#                   each with the five sections, 5 answered interview
#                   questions and 3 exercises with a Check line.
#   M-004-S2-dsru   every part 5 Check command builds with -j2 and runs
#                   ctest -R on a milestone 5 suite or a tests/concurrency_tools
#                   or tests/tsan test, or graphstore_storage_tests
#                   --gtest_filter on a milestone 5 suite.
#   M-004-S3-dsru   README links part 5 and docs/measurements.md, marks
#                   milestone 5 done, has a Concurrency section and Limits
#                   lines for one writer at a time, PoolFull for readers,
#                   network() for single-threaded use and CI without
#                   ThreadSanitizer.
#   M-004-S4-dsru   docs/measurements.md names the three milestone 5 raw
#                   files, which hold the runs the spec gives, and quotes the
#                   kill -9 SUMMARY line verbatim.
#   M-004-S5-dsru   src/storage/README.md, study guide part 2 and
#                   src/storage/buffer_pool.h hold no sentence calling the
#                   pool or the storage layer single-threaded.
#   M-004-S6-dsru   the part 5 checker on a generated guide reports exactly the
#                   missing third Check line and the -j4 first Check.
#   M-004-S7-dsru   (S7_locked) the locked tests/docs_index files hold their
#                   committed bytes.
# The section, flatten and count helpers are copied from
# tests/docs_index/index_docs_test.cmake, which is locked and so not included.

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR SCENARIO)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "concurrency_docs_test: -D${var}=... is required")
  endif()
endforeach()

set(failures 0)
set(guide5 "docs/study-guide/05-concurrency.md")
set(measurements "docs/measurements.md")
set(guide5_title "# GraphStore study guide, part 5: concurrency")
# Milestone 5 gtest suites.
set(suites SharedLatch BufferPoolConcurrency WalConcurrency
           DiskManagerConcurrency DurableStoreConcurrency
           DurableNetworkConcurrency)

macro(fail detail)
  message(SEND_ERROR "concurrency_docs_test [${SCENARIO}]: ${detail}")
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

# Sets <out> to the ctest names defined in tests/concurrency_tools and
# tests/tsan under <root>; a missing CMakeLists.txt is a failure.
function(milestone5_test_names out root)
  set(names "")
  foreach(dir concurrency_tools tsan)
    set(lists "${root}/tests/${dir}/CMakeLists.txt")
    if(EXISTS "${lists}")
      file(READ "${lists}" body)
      string(REGEX MATCHALL
        "(graphstore_concurrency_tools_test\\(|add_test\\(NAME )M[-_][0-9]+[-_]S[0-9]+[-_][a-z]+_[A-Za-z0-9_]+"
        defs "${body}")
      foreach(d IN LISTS defs)
        string(REGEX REPLACE "^(graphstore_concurrency_tools_test\\(|add_test\\(NAME )" ""
          name "${d}")
        list(APPEND names "${name}")
      endforeach()
    else()
      fail("tests/${dir}/CMakeLists.txt does not exist")
    endif()
  endforeach()
  list(REMOVE_DUPLICATES names)
  set(${out} "${names}" PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# The part 5 checker. Appends one message per structural problem of guide
# text <doc> (read with read_doc_in) to the list <out>.
function(check_guide_structure out doc)
  set(msgs "")
  set(h3s "How it works here" "Why this way" "Alternatives considered"
          "Interview questions" "Exercises")

  string(FIND "${doc}" "\n${guide5_title}\n" title_at)
  if(NOT title_at EQUAL 0)
    list(APPEND msgs "first line is not '${guide5_title}'")
  endif()

  count_matches(nparts "\n## Part [^\n]*" "${doc}")
  if(NOT nparts EQUAL 3)
    list(APPEND msgs "${nparts} '## Part' headings, expected 3")
  endif()

  set(rest "${doc}")
  set(index 0)
  while(index LESS 3)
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
  if(NOT index EQUAL 3)
    list(APPEND msgs "walked ${index} parts, expected 3")
  endif()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
endfunction()

# The part 5 Check checker. Appends one message per Check line of <doc> that
# does not build with -j2 and run a milestone 5 suite or one of the
# milestone 5 ctest names in ARGN.
function(check_guide_checks out doc)
  set(msgs "")
  set(test_names ${ARGN})
  list(JOIN suites ", " suites_txt)
  list(JOIN test_names ", " tests_txt)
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
      list(FIND test_names "${pattern}" t_at)
      if(s_at EQUAL -1 AND t_at EQUAL -1)
        list(APPEND msgs "Check runs ctest -R ${pattern}, which is neither a milestone 5 suite (${suites_txt}) nor a tests/concurrency_tools or tests/tsan test (${tests_txt}): ${cmd}")
      endif()
    elseif(cmd MATCHES "^cmake --build build -j2 && build/tests/storage/graphstore_storage_tests --gtest_filter=('([A-Za-z0-9_]+)\\.\\*'|([A-Za-z0-9_]+)\\.\\*)$")
      set(suite "${CMAKE_MATCH_2}${CMAKE_MATCH_3}")
      list(FIND suites "${suite}" s_at)
      if(s_at EQUAL -1)
        list(APPEND msgs "Check filters on ${suite}, which is not a milestone 5 suite (${suites_txt}): ${cmd}")
      endif()
    else()
      list(APPEND msgs "Check runs neither 'ctest --test-dir build -R <name> --output-on-failure' nor 'build/tests/storage/graphstore_storage_tests --gtest_filter=<Suite>.*': ${cmd}")
    endif()
  endforeach()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
endfunction()

# Reads docs/measurements/<name> into <var> (no leading newline, ';' as ',')
# and fails unless its first line equals 'args <args>'. A missing file is a
# failure and yields "". An empty <args> skips the first-line check.
function(read_raw var name args)
  set(path "${SOURCE_DIR}/docs/measurements/${name}")
  set(raw "")
  if(EXISTS "${path}" AND NOT IS_DIRECTORY "${path}")
    file(READ "${path}" raw)
    string(REPLACE ";" "," raw "${raw}")
    if(NOT args STREQUAL "")
      string(FIND "${raw}" "\n" eol)
      if(eol EQUAL -1)
        set(first "${raw}")
      else()
        string(SUBSTRING "${raw}" 0 ${eol} first)
      endif()
      if(NOT first STREQUAL "args ${args}")
        fail("docs/measurements/${name} first line is not 'args ${args}': ${first}")
      endif()
    endif()
  else()
    fail("docs/measurements/${name} does not exist")
  endif()
  set(${var} "${raw}" PARENT_SCOPE)
  set(failures ${failures} PARENT_SCOPE)
endfunction()

# ---------------------------------------------------------------------------
# M-004-S1-dsru
# ---------------------------------------------------------------------------
if(SCENARIO STREQUAL "S1")
  read_doc(doc "${guide5}")
  set(found "")
  check_guide_structure(found "${doc}")
  foreach(msg IN LISTS found)
    fail("${guide5}: ${msg}")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S2-dsru
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S2")
  read_doc(doc "${guide5}")
  milestone5_test_names(test_names "${SOURCE_DIR}")
  set(found "")
  check_guide_checks(found "${doc}" ${test_names})
  foreach(msg IN LISTS found)
    fail("${guide5}: ${msg}")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S3-dsru
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S3")
  read_doc(readme README.md)
  foreach(link "${guide5}" "${measurements}")
    string(FIND "${readme}" "](${link})" at)
    if(at EQUAL -1)
      fail("README.md has no markdown link to ${link}")
    endif()
  endforeach()

  section(roadmap "${readme}" "## Roadmap" 2)
  if(roadmap STREQUAL "")
    fail("README.md has no '## Roadmap' section")
  endif()
  if(NOT roadmap MATCHES "\n5\\. [^\n]*\\(done\\)")
    fail("README.md Roadmap does not mark milestone 5 done ('5. ... (done)')")
  endif()

  section(concurrency "${readme}" "## Concurrency" 2)
  string(REGEX MATCH "[^ \n\t]" concurrency_text "${concurrency}")
  if(concurrency_text STREQUAL "")
    fail("README.md has no '## Concurrency' section with text")
  endif()

  section(limits "${readme}" "## Limits" 2)
  if(limits STREQUAL "")
    fail("README.md has no '## Limits' section")
  endif()
  string(REGEX MATCHALL "\n- [^\n]*(\n  +[^\n]+)*" limit_items "${limits}")
  set(have_writer FALSE)
  set(have_poolfull FALSE)
  set(have_network FALSE)
  set(have_tsan FALSE)
  foreach(item IN LISTS limit_items)
    flatten(f "${item}")
    if(f MATCHES "one writer at a time")
      set(have_writer TRUE)
    endif()
    if(f MATCHES "poolfull" AND f MATCHES "reader")
      set(have_poolfull TRUE)
    endif()
    if(f MATCHES "network\\(\\)" AND f MATCHES "single[- ]thread")
      set(have_network TRUE)
    endif()
    if(f MATCHES "threadsanitizer" AND f MATCHES "(^|[^a-z])ci([^a-z]|$)")
      set(have_tsan TRUE)
    endif()
  endforeach()
  if(NOT have_writer)
    fail("README.md Limits has no line naming one writer at a time")
  endif()
  if(NOT have_poolfull)
    fail("README.md Limits has no line naming PoolFull for a reader")
  endif()
  if(NOT have_network)
    fail("README.md Limits has no line saying network() is for single-threaded use")
  endif()
  if(NOT have_tsan)
    fail("README.md Limits has no line saying CI does not run ThreadSanitizer")
  endif()

# ---------------------------------------------------------------------------
# M-004-S4-dsru
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S4")
  read_doc(doc "${measurements}")
  foreach(name m5-read-threads.txt m5-kill9-threads.txt m5-tsan-suite.txt)
    string(FIND "${doc}" "measurements/${name}" at)
    if(at EQUAL -1)
      fail("${measurements} does not name docs/measurements/${name}")
    endif()
  endforeach()
  foreach(heading "## Machine and build, milestone 5"
                  "## Read speed with 1, 2, 4 and 8 threads"
                  "## kill -9 loop with several writer threads, milestone 5"
                  "## ThreadSanitizer suite, milestone 5")
    string(FIND "${doc}" "\n${heading}\n" at)
    if(at EQUAL -1)
      fail("${measurements} has no '${heading}' section")
    endif()
  endforeach()

  # Read speed: one read line per thread count 1, 2, 4 and 8, and agree.
  read_raw(reads m5-read-threads.txt
    "build-release/tools/lookup/graphstore_read_threads build-release/m5meas/rt 100000 500000 30000 20261225")
  count_matches(nread "(^|\n)read [^\n]*" "${reads}")
  if(NOT nread EQUAL 4)
    fail("m5-read-threads.txt holds ${nread} read lines, expected 4")
  endif()
  foreach(t 1 2 4 8)
    count_matches(n "(^|\n)read threads=${t} lookups=30000 [^\n]*" "${reads}")
    if(NOT n EQUAL 1)
      fail("m5-read-threads.txt holds ${n} 'read threads=${t} lookups=30000' lines, expected 1")
    endif()
  endforeach()
  count_matches(nagree "(^|\n)agree [^\n]*" "${reads}")
  count_matches(nagree_ok "(^|\n)agree equal=1(\n|$)" "${reads}")
  if(NOT nagree EQUAL 1 OR NOT nagree_ok EQUAL 1)
    fail("m5-read-threads.txt does not hold exactly one agree line, 'agree equal=1'")
  endif()
  count_matches(n "(^|\n)loaded users=100000 friendships=500000 [^\n]*" "${reads}")
  if(NOT n EQUAL 1)
    fail("m5-read-threads.txt holds ${n} 'loaded users=100000 friendships=500000' lines, expected 1")
  endif()

  # kill -9 loop with writer and reader threads: 100 rounds, one SUMMARY.
  read_raw(kill9 m5-kill9-threads.txt
    "build-release/tools/crash/graphstore_crash build-release/m5meas/k9 100 20261225 64 4 4")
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
        fail("m5-kill9-threads.txt round line does not end with index=ok: ${l}")
      endif()
    elseif(l MATCHES "^SUMMARY ")
      math(EXPR nsummary "${nsummary} + 1")
      set(summary "${l}")
    endif()
  endforeach()
  if(NOT nround EQUAL 100)
    fail("m5-kill9-threads.txt holds ${nround} round lines, expected 100")
  endif()
  if(NOT nround_ok EQUAL 100)
    fail("m5-kill9-threads.txt holds ${nround_ok} round lines with index=ok, expected 100")
  endif()
  if(NOT nsummary EQUAL 1 OR NOT summary MATCHES "^SUMMARY rounds=100 writers=4 readers=4 ")
    fail("m5-kill9-threads.txt does not hold exactly one 'SUMMARY rounds=100 writers=4 readers=4' line")
  else()
    section(k9 "${doc}" "## kill -9 loop with several writer threads, milestone 5" 2)
    string(FIND "${k9}" "${summary}" sum_at)
    if(sum_at EQUAL -1)
      fail("${measurements} '## kill -9 loop with several writer threads, milestone 5' does not quote the SUMMARY line verbatim: ${summary}")
    endif()
  endif()

  # ThreadSanitizer suite: every test passed and no TSan warning.
  read_raw(tsan m5-tsan-suite.txt "")
  count_matches(npassed "(^|\n)100% tests passed(, 0 tests failed)? out of [1-9][0-9]*(\n|$)" "${tsan}")
  if(NOT npassed EQUAL 1)
    fail("m5-tsan-suite.txt does not hold one '100% tests passed[, 0 tests failed] out of N' line")
  endif()
  count_matches(nwarn "(^|[ \n])tsan_warnings=[0-9]+" "${tsan}")
  count_matches(nwarn0 "(^|[ \n])tsan_warnings=0([ \n]|$)" "${tsan}")
  if(NOT nwarn EQUAL 1 OR NOT nwarn0 EQUAL 1)
    fail("m5-tsan-suite.txt does not hold exactly one tsan_warnings value, tsan_warnings=0")
  endif()

# ---------------------------------------------------------------------------
# M-004-S5-dsru
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S5")
  foreach(rel src/storage/README.md docs/study-guide/02-storage-engine.md
              src/storage/buffer_pool.h)
    read_doc(text "${rel}")
    # Comment markers and line breaks are dropped so a sentence that wraps
    # over several lines or comment lines reads as one.
    string(REGEX REPLACE "\n[ \t]*(//+|\\*)?[ \t]*" " " text "${text}")
    string(REGEX REPLACE "  +" " " text "${text}")
    string(REGEX MATCHALL "[^.!?]*[Ss]ingle[- ][Tt]hreaded[^.!?]*[.!?]?" hits "${text}")
    foreach(h IN LISTS hits)
      string(STRIP "${h}" h)
      fail("${rel} says the pool or storage is single-threaded: ${h}")
    endforeach()
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S6-dsru
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S6")
  if(NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "concurrency_docs_test [S6]: -DWORK_DIR=... is required")
  endif()
  file(REMOVE_RECURSE "${WORK_DIR}")
  file(MAKE_DIRECTORY "${WORK_DIR}/docs/study-guide")

  # A guide that passes both checkers, then the two defects: the first Check
  # (part 1, exercise 1) builds with -j4 and the third exercise (part 1,
  # exercise 3) has no Check line.
  set(good "cmake --build build -j2 && ctest --test-dir build -R SharedLatch --output-on-failure")
  set(text "${guide5_title}\n\nIntro.\n")
  foreach(p 1 2 3)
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
        set(cmd "cmake --build build -j4 && ctest --test-dir build -R SharedLatch --output-on-failure")
      endif()
      string(APPEND text "${e}. **Goal:** exercise ${e}.\n")
      if(NOT (p EQUAL 1 AND e EQUAL 3))
        string(APPEND text "   **Check:** `${cmd}`\n")
      endif()
    endforeach()
  endforeach()
  file(WRITE "${WORK_DIR}/${guide5}" "${text}")

  read_doc_in(gen "${WORK_DIR}" "${guide5}")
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
# M-004-S7-dsru (locked tests/docs_index files keep their committed bytes)
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S7_locked")
  foreach(pair
      "tests/docs_index/CMakeLists.txt|6cb0f19c505091c548c2269e5586d49416c305545ab265842ba678735a5a45d2"
      "tests/docs_index/index_docs_test.cmake|a0f64edb03f4ee151e665a8760940d2869c3111d11ce2eb085b991ee13142c65")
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
  message(FATAL_ERROR "concurrency_docs_test: unknown SCENARIO '${SCENARIO}'")
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "concurrency_docs_test [${SCENARIO}]: ${failures} failure(s)")
endif()
message(STATUS "concurrency_docs_test [${SCENARIO}]: passed")
