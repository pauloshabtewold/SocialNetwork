# cmake -P script behind the M_004_*_sxcl_* ctest tests (milestone 6 docs).
#   -DSOURCE_DIR=<repo root>
#   -DSCENARIO=<S1|S2|S3|S4|S5|S6|S8>
#   -DWORK_DIR=<scratch dir>   (S5, S6, S8)
# Scenarios:
#   M-004-S1-nqlr   study guide part 6 starts with its title and has 3 parts,
#                   each with the five sections, 5 answered interview
#                   questions and 3 exercises with a Check line.
#   M-004-S2-nqlr   README.md states GraphStore: What it is, Architecture with
#                   a fenced diagram, Quickstart running graphstore shell,
#                   Command-line tool, Design choices, Numbers linking
#                   docs/measurements.md and the eight m6 raw files, Roadmap
#                   item 6 done and linking part 6, More linking part 6 and
#                   the Limits lines for Qt and for suggestions and distance.
#   M-004-S3-nqlr   study guide parts 1 to 6 pass the structure checker, with
#                   4 parts in parts 1 to 4 and 3 in parts 5 and 6.
#   M-004-S4-nqlr   every part 6 Check command builds with -j2 and runs ctest
#                   -R on a ctest name of tests/cli_tools, tests/bench_tools,
#                   tests/docs_measure or tests/docs_final, or
#                   graphstore_cli_tests --gtest_filter on CliCommands or
#                   CliProperty.
#   M-004-S5-nqlr   the part 6 checker on a generated guide reports exactly the
#                   missing third Check line and the -j4 first Check.
#   M-004-S6-nqlr   the README checker on a generated README reports exactly
#                   the missing m6-graph-small.txt link and the missing
#                   Roadmap '6. ... (done)' item.
#   M-004-S8-nqlr   every number of two or more digits left in part 6 after
#                   the storage_docs S3 stripping is a design constant or a
#                   whole number in a docs/measurements/m6-*.txt file; on a
#                   generated part 6 holding 7654321 exactly that number is
#                   reported.
# The structure, Check, section, flatten and count helpers are copied from
# tests/docs_concurrency/concurrency_docs_test.cmake and the number stripping
# from tests/docs/storage_docs_test.cmake; both are locked and so not
# included.

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR SCENARIO)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "final_docs_test: -D${var}=... is required")
  endif()
endforeach()

set(failures 0)
set(guide6 "docs/study-guide/06-cli-benchmarks.md")
set(guide6_title "# GraphStore study guide, part 6: command-line tool and benchmarks")
set(measurements "docs/measurements.md")
# Milestone 6 gtest suites of graphstore_cli_tests.
set(suites CliCommands CliProperty)
# The eight milestone 6 raw files.
set(m6_files m6-suite.txt m6-load.txt m6-lookup-time.txt m6-read-threads.txt
             m6-recovery-time.txt m6-recovery-large.txt m6-graph-large.txt
             m6-graph-small.txt)
# Design constants the docs may state (tests/docs/storage_docs_test.cmake S3).
set(design_constants 4096 32 36 4056 28 4028 503 64)

macro(fail detail)
  message(SEND_ERROR "final_docs_test [${SCENARIO}]: ${detail}")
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

# Sets <out> to the ctest names defined in tests/cli_tools, tests/bench_tools,
# tests/docs_measure and tests/docs_final under <root>; a missing
# CMakeLists.txt is a failure.
function(m6_test_names out root)
  set(names "")
  foreach(dir cli_tools bench_tools docs_measure docs_final)
    set(lists "${root}/tests/${dir}/CMakeLists.txt")
    if(EXISTS "${lists}")
      file(READ "${lists}" body)
      string(REGEX MATCHALL
        "(graphstore_[a-z_]+_test\\(|add_test\\(NAME )M[-_][0-9]+[-_]S[0-9]+[-_][a-z]+_[A-Za-z0-9_]+"
        defs "${body}")
      foreach(d IN LISTS defs)
        string(REGEX REPLACE "^(graphstore_[a-z_]+_test\\(|add_test\\(NAME )" ""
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

# The guide structure checker. Appends one message per structural problem of
# guide text <doc> (read with read_doc_in) to the list <out>: the first line
# must be <title> and the guide must have <nparts> '## Part' headings, each
# with the five sections, 5 answered interview questions and 3 exercises
# with a Check line.
function(check_guide_structure out doc title nparts)
  set(msgs "")
  set(h3s "How it works here" "Why this way" "Alternatives considered"
          "Interview questions" "Exercises")

  string(FIND "${doc}" "\n${title}\n" title_at)
  if(NOT title_at EQUAL 0)
    list(APPEND msgs "first line is not '${title}'")
  endif()

  count_matches(nfound "\n## Part [^\n]*" "${doc}")
  if(NOT nfound EQUAL nparts)
    list(APPEND msgs "${nfound} '## Part' headings, expected ${nparts}")
  endif()

  set(rest "${doc}")
  set(index 0)
  while(index LESS nparts)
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
  if(NOT index EQUAL nparts)
    list(APPEND msgs "walked ${index} parts, expected ${nparts}")
  endif()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
endfunction()

# The part 6 Check checker. Appends one message per Check line of <doc> that
# does not build with -j2 and run ctest -R on one of the ctest names <names>
# or graphstore_cli_tests --gtest_filter on one of the suites <suite_list>.
function(check_guide_checks out doc names suite_list)
  set(msgs "")
  list(JOIN suite_list ", " suites_txt)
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
      list(FIND names "${pattern}" t_at)
      if(t_at EQUAL -1)
        list(APPEND msgs "Check runs ctest -R ${pattern}, which is not a ctest name of tests/cli_tools, tests/bench_tools, tests/docs_measure or tests/docs_final: ${cmd}")
      endif()
    elseif(cmd MATCHES "^cmake --build build -j2 && build/tests/cli_tools/graphstore_cli_tests --gtest_filter=('([A-Za-z0-9_]+)\\.\\*'|([A-Za-z0-9_]+)\\.\\*)$")
      set(suite "${CMAKE_MATCH_2}${CMAKE_MATCH_3}")
      list(FIND suite_list "${suite}" s_at)
      if(s_at EQUAL -1)
        list(APPEND msgs "Check filters on ${suite}, which is not a milestone 6 suite (${suites_txt}): ${cmd}")
      endif()
    else()
      list(APPEND msgs "Check runs neither 'ctest --test-dir build -R <name> --output-on-failure' nor 'build/tests/cli_tools/graphstore_cli_tests --gtest_filter=<Suite>.*': ${cmd}")
    endif()
  endforeach()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
endfunction()

# True in <out> when section <heading> of <text> holds a non-blank character.
function(has_section_text out text heading)
  section(body "${text}" "${heading}" 2)
  string(REGEX MATCH "[^ \n\t]" any "${body}")
  if(any STREQUAL "")
    set(${out} FALSE PARENT_SCOPE)
  else()
    set(${out} TRUE PARENT_SCOPE)
  endif()
endfunction()

# The README checker. Appends one message per S2 rule README text <text>
# (read with read_doc_in) breaks to the list <out>.
function(check_readme out text)
  set(msgs "")
  set(part6_link "](${guide6})")

  string(FIND "${text}" "\n# GraphStore\n" title_at)
  if(NOT title_at EQUAL 0)
    list(APPEND msgs "README first line is not '# GraphStore'")
  endif()

  foreach(h "## What it is" "## Command-line tool" "## Design choices")
    has_section_text(ok "${text}" "${h}")
    if(NOT ok)
      list(APPEND msgs "README has no '${h}' section with text")
    endif()
  endforeach()

  section(arch "${text}" "## Architecture" 2)
  count_matches(nfence "\n```" "${arch}")
  if(nfence LESS 2)
    list(APPEND msgs "README '## Architecture' holds no fenced block")
  endif()

  section(quick "${text}" "## Quickstart" 2)
  string(FIND "${quick}" "graphstore shell" shell_at)
  if(shell_at EQUAL -1)
    list(APPEND msgs "README '## Quickstart' does not run 'graphstore shell'")
  endif()

  section(numbers "${text}" "## Numbers" 2)
  if(numbers STREQUAL "")
    list(APPEND msgs "README has no '## Numbers' section")
  endif()
  foreach(link "${measurements}")
    string(FIND "${numbers}" "](${link})" at)
    if(at EQUAL -1)
      list(APPEND msgs "README '## Numbers' has no link to ${link}")
    endif()
  endforeach()
  foreach(f IN LISTS m6_files)
    string(FIND "${numbers}" "](docs/measurements/${f})" at)
    if(at EQUAL -1)
      list(APPEND msgs "README '## Numbers' has no link to docs/measurements/${f}")
    endif()
  endforeach()

  # Roadmap item 6, its continuation lines included.
  section(roadmap "${text}" "## Roadmap" 2)
  string(REGEX MATCHALL "\n[0-9]+\\. [^\n]*(\n   +[^\n]+)*" items "${roadmap}")
  set(item6 "")
  foreach(item IN LISTS items)
    if(item MATCHES "^\n6\\. ")
      set(item6 "${item}")
    endif()
  endforeach()
  string(FIND "${item6}" "(done)" done_at)
  if(item6 STREQUAL "" OR done_at EQUAL -1)
    list(APPEND msgs "README Roadmap has no '6. ... (done)' item")
  endif()
  string(FIND "${item6}" "${part6_link}" item6_link_at)
  if(item6_link_at EQUAL -1)
    list(APPEND msgs "README Roadmap item 6 has no link to ${guide6}")
  endif()

  section(more "${text}" "## More" 2)
  string(FIND "${more}" "${part6_link}" more_at)
  if(more_at EQUAL -1)
    list(APPEND msgs "README '## More' has no link to ${guide6}")
  endif()

  section(limits "${text}" "## Limits" 2)
  string(REGEX MATCHALL "\n- [^\n]*(\n  +[^\n]+)*" limit_items "${limits}")
  set(have_qt FALSE)
  set(have_bfs FALSE)
  foreach(item IN LISTS limit_items)
    flatten(f "${item}")
    if(f MATCHES "(^|[^a-z])qt([^a-z]|$)" AND f MATCHES "(^|[^a-z])cli([^a-z]|$)"
       AND f MATCHES "demo")
      set(have_qt TRUE)
    endif()
    if(f MATCHES "suggestions" AND f MATCHES "distance"
       AND f MATCHES "one ([a-z-]+ )?search per user")
      set(have_bfs TRUE)
    endif()
  endforeach()
  if(NOT have_qt)
    list(APPEND msgs "README Limits has no line naming Qt with the CLI as the demo")
  endif()
  if(NOT have_bfs)
    list(APPEND msgs "README Limits has no line naming suggestions and distance with one search per user")
  endif()

  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
endfunction()

# The part 6 number tracer. Appends one message per number of two or more
# digits that guide text <doc> states, after the storage_docs S3 stripping,
# and that is neither a design constant nor a whole number of a
# docs/measurements/m6-*.txt file under <root>.
function(check_guide_numbers out doc root)
  set(msgs "")
  set(allowed ${design_constants})
  file(GLOB raw_files "${root}/docs/measurements/m6-*.txt")
  foreach(rf IN LISTS raw_files)
    file(READ "${rf}" raw)
    string(REPLACE ";" "," raw "${raw}")
    string(REGEX MATCHALL "[0-9]+(\\.[0-9]+)*" raw_numbers "${raw}")
    list(APPEND allowed ${raw_numbers})
  endforeach()
  list(REMOVE_DUPLICATES allowed)

  # Stripping copied from tests/docs/storage_docs_test.cmake S3.
  set(t "${doc}")
  string(REGEX REPLACE "0xCBF43926u?" " " t "${t}")
  if(t MATCHES "0[xX][0-9A-Fa-f]+")
    list(APPEND msgs "states hex value ${CMAKE_MATCH_0}, only 0xCBF43926 is allowed")
  endif()

  # Remove digits that are not quantities: list markers, milestone and part
  # ordinals, tool versions, man-page sections, paths and identifiers.
  string(REGEX REPLACE "\n *[0-9]+\\. " "\n " t "${t}")
  string(REGEX REPLACE "[Mm]ilestones? [0-9]+" " " t "${t}")
  string(REGEX REPLACE "[Mm]ilestone-[0-9]+" " " t "${t}")
  string(REGEX REPLACE "[Pp]arts? [0-9]+" " " t "${t}")
  string(REGEX REPLACE "v[0-9]+(\\.[0-9]+)+" " " t "${t}")
  string(REGEX REPLACE "CMake [0-9]+(\\.[0-9]+)+" " " t "${t}")
  string(REGEX REPLACE "C\\+\\+[0-9]+" " " t "${t}")
  string(REGEX REPLACE "[A-Za-z_]+\\([0-9]\\)" " " t "${t}")
  string(REGEX REPLACE "[A-Za-z0-9_.+-]*[A-Za-z_][A-Za-z0-9_.+-]*/[A-Za-z0-9_./+*-]*" " " t "${t}")
  string(REGEX REPLACE "[A-Za-z0-9_.+-]*/[A-Za-z0-9_.+-]*[A-Za-z_][A-Za-z0-9_./+*-]*" " " t "${t}")
  string(REGEX REPLACE "[0-9]+-[a-z][A-Za-z0-9_.-]*\\.md" " " t "${t}")
  string(REGEX REPLACE "[A-Za-z_][A-Za-z0-9_+]*[0-9][A-Za-z0-9_]*" " " t "${t}")
  string(REGEX REPLACE "[0-9]+[A-Za-z_][A-Za-z0-9_]*" " " t "${t}")

  string(REGEX MATCHALL "[0-9]+(\\.[0-9]+)*" numbers "${t}")
  foreach(num IN LISTS numbers)
    string(REPLACE "." "" digits "${num}")
    string(LENGTH "${digits}" ndigits)
    if(ndigits LESS 2)
      continue()
    endif()
    list(FIND allowed "${num}" num_at)
    if(num_at EQUAL -1)
      list(APPEND msgs "states ${num}, which is neither a design constant nor a whole number in a docs/measurements/m6-*.txt file")
    endif()
  endforeach()
  set(acc ${${out}})
  list(APPEND acc ${msgs})
  set(${out} "${acc}" PARENT_SCOPE)
endfunction()

# Writes a guide under <root> that passes the structure and Check checkers
# when <bad_j4> and <drop_check3> are FALSE; <bad_j4> makes the first Check
# (part 1, exercise 1) build with -j4 and <drop_check3> leaves the third
# exercise of part 1 without a Check line.
function(write_generated_guide root bad_j4 drop_check3)
  set(good "cmake --build build -j2 && build/tests/cli_tools/graphstore_cli_tests --gtest_filter=CliCommands.*")
  set(text "${guide6_title}\n\nIntro.\n")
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
      if(bad_j4 AND p EQUAL 1 AND e EQUAL 1)
        set(cmd "cmake --build build -j4 && build/tests/cli_tools/graphstore_cli_tests --gtest_filter=CliCommands.*")
      endif()
      string(APPEND text "${e}. **Goal:** exercise ${e}.\n")
      if(NOT (drop_check3 AND p EQUAL 1 AND e EQUAL 3))
        string(APPEND text "   **Check:** `${cmd}`\n")
      endif()
    endforeach()
  endforeach()
  file(MAKE_DIRECTORY "${root}/docs/study-guide")
  file(WRITE "${root}/${guide6}" "${text}")
endfunction()

# ---------------------------------------------------------------------------
# M-004-S1-nqlr
# ---------------------------------------------------------------------------
if(SCENARIO STREQUAL "S1")
  read_doc(doc "${guide6}")
  set(found "")
  check_guide_structure(found "${doc}" "${guide6_title}" 3)
  foreach(msg IN LISTS found)
    fail("${guide6}: ${msg}")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S2-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S2")
  read_doc(readme README.md)
  set(found "")
  check_readme(found "${readme}")
  foreach(msg IN LISTS found)
    fail("${msg}")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S3-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S3")
  foreach(entry
      "1|01-modern-base.md|4"
      "2|02-storage-engine.md|4"
      "3|03-wal-recovery.md|4"
      "4|04-btree-index.md|4"
      "5|05-concurrency.md|3"
      "6|06-cli-benchmarks.md|3")
    string(REPLACE "|" ";" entry "${entry}")
    list(GET entry 0 n)
    list(GET entry 1 file)
    list(GET entry 2 nparts)
    set(rel "docs/study-guide/${file}")
    read_doc(doc "${rel}")
    if(doc STREQUAL "")
      continue()
    endif()
    string(REGEX MATCH "^\n[^\n]*" first "${doc}")
    string(SUBSTRING "${first}" 1 -1 first)
    if(NOT first MATCHES "^# GraphStore study guide, part ${n}: [^\n]+$")
      fail("${rel}: first line is not '# GraphStore study guide, part ${n}: ...': ${first}")
    endif()
    set(found "")
    check_guide_structure(found "${doc}" "${first}" ${nparts})
    foreach(msg IN LISTS found)
      fail("${rel}: ${msg}")
    endforeach()
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S4-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S4")
  read_doc(doc "${guide6}")
  m6_test_names(test_names "${SOURCE_DIR}")
  set(found "")
  check_guide_checks(found "${doc}" "${test_names}" "${suites}")
  foreach(msg IN LISTS found)
    fail("${guide6}: ${msg}")
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S5-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S5")
  if(NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "final_docs_test [S5]: -DWORK_DIR=... is required")
  endif()
  file(REMOVE_RECURSE "${WORK_DIR}")
  m6_test_names(test_names "${SOURCE_DIR}")

  # The same generated guide without defects passes both checkers.
  write_generated_guide("${WORK_DIR}/clean" FALSE FALSE)
  read_doc_in(clean "${WORK_DIR}/clean" "${guide6}")
  set(found "")
  check_guide_structure(found "${clean}" "${guide6_title}" 3)
  check_guide_checks(found "${clean}" "${test_names}" "${suites}")
  list(LENGTH found nclean)
  if(NOT nclean EQUAL 0)
    fail("checker reported ${nclean} failures on the clean generated guide, expected 0: ${found}")
  endif()

  write_generated_guide("${WORK_DIR}/bad" TRUE TRUE)
  read_doc_in(gen "${WORK_DIR}/bad" "${guide6}")
  set(found "")
  check_guide_structure(found "${gen}" "${guide6_title}" 3)
  check_guide_checks(found "${gen}" "${test_names}" "${suites}")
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
# M-004-S6-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S6")
  if(NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "final_docs_test [S6]: -DWORK_DIR=... is required")
  endif()
  file(REMOVE_RECURSE "${WORK_DIR}")
  file(MAKE_DIRECTORY "${WORK_DIR}")

  # A README that passes the checker when <drop> is FALSE; with <drop> TRUE it
  # lacks the m6-graph-small.txt link and Roadmap item 6 is not done.
  foreach(drop FALSE TRUE)
    string(CONCAT text "# GraphStore\n\n## What it is\n\nA small graph database.\n\n"
      "## Architecture\n\n```\ngraphstore -> DurableNetwork -> DurableStore\n```\n\n"
      "## Quickstart\n\n```\nbuild/tools/cli/graphstore shell store\n```\n\n"
      "Run graphstore shell on the store.\n\n"
      "## Command-line tool\n\nCommands.\n\n"
      "## Design choices\n\nChoices.\n\n"
      "## Numbers\n\nSee [measurements](${measurements}).\n\n")
    foreach(f IN LISTS m6_files)
      if(NOT (drop AND f STREQUAL "m6-graph-small.txt"))
        string(APPEND text "- [${f}](docs/measurements/${f})\n")
      endif()
    endforeach()
    string(APPEND text "\n## Roadmap\n\n1. Modern base (done).\n")
    if(drop)
      string(APPEND text "6. Benchmarks and a command-line tool, explained in\n"
        "   [part 6 of the study guide](${guide6}).\n")
    else()
      string(APPEND text "6. Benchmarks and a command-line tool (done), explained in\n"
        "   [part 6 of the study guide](${guide6}).\n")
    endif()
    string(APPEND text "\n## Limits\n\n"
      "- Qt was dropped; the CLI shell is the demo\n"
      "- suggestions and distance run one breadth-first search per user, so they\n"
      "  take time that grows with users times friendships\n"
      "\n## More\n\n- [Study guide, part 6](${guide6})\n")
    file(WRITE "${WORK_DIR}/README-${drop}.md" "${text}")
    read_doc_in(gen "${WORK_DIR}" "README-${drop}.md")
    set(found "")
    check_readme(found "${gen}")
    list(LENGTH found nfound)
    if(NOT drop)
      if(NOT nfound EQUAL 0)
        fail("README checker reported ${nfound} failures on the clean generated README, expected 0: ${found}")
      endif()
    elseif(NOT nfound EQUAL 2)
      fail("README checker reported ${nfound} failures, expected exactly 2: ${found}")
    else()
      list(GET found 0 first)
      list(GET found 1 second)
      if(NOT first STREQUAL "README '## Numbers' has no link to docs/measurements/m6-graph-small.txt")
        fail("first reported failure is not the missing m6-graph-small.txt link: ${first}")
      endif()
      if(NOT second STREQUAL "README Roadmap has no '6. ... (done)' item")
        fail("second reported failure is not the missing Roadmap '6. ... (done)' item: ${second}")
      endif()
    endif()
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S8-nqlr
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S8")
  if(NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "final_docs_test [S8]: -DWORK_DIR=... is required")
  endif()

  read_doc(doc "${guide6}")
  if(NOT doc STREQUAL "")
    set(found "")
    check_guide_numbers(found "${doc}" "${SOURCE_DIR}")
    foreach(msg IN LISTS found)
      fail("${guide6}: ${msg}")
    endforeach()
  endif()

  # A generated tree: one synthetic raw file and a part 6 quoting a design
  # constant, two numbers from that file, stripped ordinals, paths and
  # identifiers, and the one untraced number 7654321.
  file(REMOVE_RECURSE "${WORK_DIR}")
  file(MAKE_DIRECTORY "${WORK_DIR}/docs/measurements" "${WORK_DIR}/docs/study-guide")
  file(WRITE "${WORK_DIR}/docs/measurements/m6-synthetic.txt"
    "args synthetic\nloaded users=123457 friendships=24680\n")
  file(WRITE "${WORK_DIR}/${guide6}"
    "${guide6_title}\n\n"
    "This is part 6, for milestone 6. Pages hold 4096 bytes.\n"
    "The load in docs/measurements/m6-synthetic.txt read 123457 users and 24680\n"
    "friendships; see tools/bench/bench_suite.sh and M_004_S8_sxcl_part6NumbersTraced.\n"
    "\n10. A list item with 7 threads.\n"
    "Another run reported 7654321.\n")
  read_doc_in(gen "${WORK_DIR}" "${guide6}")
  set(found "")
  check_guide_numbers(found "${gen}" "${WORK_DIR}")
  list(LENGTH found nfound)
  if(NOT nfound EQUAL 1)
    fail("number tracer reported ${nfound} numbers on the generated part 6, expected exactly 7654321: ${found}")
  else()
    list(GET found 0 only)
    if(NOT only MATCHES "(^|[^0-9])7654321([^0-9]|$)")
      fail("number tracer did not name 7654321: ${only}")
    endif()
  endif()

else()
  message(FATAL_ERROR "final_docs_test: unknown SCENARIO '${SCENARIO}'")
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "final_docs_test [${SCENARIO}]: ${failures} failure(s)")
endif()
message(STATUS "final_docs_test [${SCENARIO}]: passed")
