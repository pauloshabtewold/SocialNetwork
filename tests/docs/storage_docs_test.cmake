# cmake -P script behind the M_004_* ctest tests (documentation milestone).
#   -DSOURCE_DIR=<repo root>
#   -DSCENARIO=<S1|S2|S3|S4|S5_keep|S5_names>
# Scenarios:
#   M-004-S1-xfkd   study guide part 2 has 4 parts, each with the five sections,
#                   5 answered interview questions and 3 exercises with a Check.
#   M-004-S2-xfkd   every Check command builds with -j2 and runs ctest -R or
#                   graphstore_storage_tests --gtest_filter on an existing suite.
#   M-004-S3-xfkd   every number in the three storage docs is a design constant
#                   or the CRC32 check value; no timing, test count or rounding.
#   M-004-S4-xfkd   README links both new docs, which exist, and README Limits and
#                   src/storage/README.md say a failed or interrupted store save
#                   loses the previous store file.
#   M-004-S5-xfkd   part 1 changes only at lines 15, 17-18, 61-62, 65-67, 86-89 and
#                   197-198 (S5_keep, holds on the milestone-1 text) and those
#                   lines name the storage targets and tests/storage (S5_names).
#                   src/graph/README.md stays byte-unchanged (S5_keep).

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR SCENARIO)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "storage_docs_test: -D${var}=... is required")
  endif()
endforeach()

set(failures 0)
set(guide2 "docs/study-guide/02-storage-engine.md")
set(guide1 "docs/study-guide/01-modern-base.md")
set(storage_readme "src/storage/README.md")
set(suites Crc32 Page DiskManager BufferPool SlottedPage UserStore NetworkStore)

macro(fail detail)
  message(SEND_ERROR "storage_docs_test [${SCENARIO}]: ${detail}")
  math(EXPR failures "${failures} + 1")
endmacro()

# Reads <rel> under SOURCE_DIR into <var> with a leading newline (so "\n#"
# matches a heading on line 1) and ';' replaced by ',' so list commands do
# not split matches. A missing file is a failure and yields "".
macro(read_doc var rel)
  if(EXISTS "${SOURCE_DIR}/${rel}")
    file(READ "${SOURCE_DIR}/${rel}" _raw)
    string(REPLACE ";" "," _raw "${_raw}")
    set(${var} "\n${_raw}")
  else()
    fail("${rel} does not exist")
    set(${var} "")
  endif()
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

# ---------------------------------------------------------------------------
# M-004-S1-xfkd
# ---------------------------------------------------------------------------
if(SCENARIO STREQUAL "S1")
  read_doc(doc "${guide2}")
  set(h3s "How it works here" "Why this way" "Alternatives considered"
          "Interview questions" "Exercises")

  if(NOT doc MATCHES "^\n# GraphStore study guide, part 2: storage engine\n")
    fail("first line is not '# GraphStore study guide, part 2: storage engine'")
  endif()

  count_matches(nparts "\n## Part [^\n]*" "${doc}")
  if(NOT nparts EQUAL 4)
    fail("${nparts} '## Part' headings, expected 4")
  endif()
  foreach(h IN LISTS h3s)
    count_matches(n "\n### ${h}\n" "${doc}")
    if(NOT n EQUAL 4)
      fail("${n} '### ${h}' headings, expected 4")
    endif()
  endforeach()

  # Each part title names its topic, in this order.
  set(topic_1 "page" "checksum")
  set(topic_2 "disk manager" "durab")
  set(topic_3 "buffer pool")
  set(topic_4 "slotted" "record" "store")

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

    string(REGEX MATCH "^\n## Part [^\n]*" title "${chunk}")
    string(TOLOWER "${title}" title)
    foreach(word IN LISTS topic_${index})
      string(FIND "${title}" "${word}" at)
      if(at EQUAL -1)
        fail("part ${index} title '${title}' does not name '${word}'")
      endif()
    endforeach()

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
# M-004-S2-xfkd
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S2")
  read_doc(doc "${guide2}")

  # Suites that tests/storage really defines.
  file(GLOB test_sources "${SOURCE_DIR}/tests/storage/*.cpp")
  set(defined_suites "")
  foreach(src IN LISTS test_sources)
    file(READ "${src}" body)
    string(REGEX MATCHALL "TEST(_F)?\\([A-Za-z0-9_]+," defs "${body}")
    foreach(d IN LISTS defs)
      string(REGEX REPLACE "^TEST(_F)?\\(([A-Za-z0-9_]+),$" "\\2" name "${d}")
      list(APPEND defined_suites "${name}")
    endforeach()
  endforeach()

  string(REGEX MATCHALL "\\*\\*Check:\\*\\*[^\n]*" checks "${doc}")
  list(LENGTH checks nchecks)
  if(nchecks EQUAL 0)
    fail("${guide2} holds no '**Check:**' line")
  endif()

  foreach(line IN LISTS checks)
    if(NOT line MATCHES "`([^`]+)`")
      fail("Check line has no backticked command: ${line}")
      continue()
    endif()
    set(cmd "${CMAKE_MATCH_1}")

    if(NOT cmd MATCHES "^cmake --build build -j2 && ")
      fail("Check does not start with 'cmake --build build -j2 && ': ${cmd}")
    endif()
    string(REGEX MATCHALL "-j[0-9]+" jobs "${cmd}")
    foreach(j IN LISTS jobs)
      if(NOT j STREQUAL "-j2")
        fail("Check uses ${j}, only -j2 is allowed: ${cmd}")
      endif()
    endforeach()
    if(cmd MATCHES "--parallel")
      fail("Check uses --parallel, only -j2 is allowed: ${cmd}")
    endif()

    set(pattern "")
    if(cmd MATCHES "&& ctest --test-dir build " AND cmd MATCHES " -R +['\"]?([^ '\"]+)")
      set(pattern "${CMAKE_MATCH_1}")
    elseif(cmd MATCHES "&& build/tests/storage/graphstore_storage_tests --gtest_filter=['\"]?([^ '\"]+)")
      set(pattern "${CMAKE_MATCH_1}")
    else()
      fail("Check runs neither 'ctest --test-dir build -R' nor "
        "'build/tests/storage/graphstore_storage_tests --gtest_filter=': ${cmd}")
      continue()
    endif()

    set(named "")
    foreach(s IN LISTS suites)
      if(pattern MATCHES "(^|[^A-Za-z0-9])${s}([^A-Za-z0-9]|$)")
        list(APPEND named "${s}")
      endif()
    endforeach()
    if(named STREQUAL "")
      fail("Check pattern '${pattern}' names none of ${suites}: ${cmd}")
    endif()
    foreach(s IN LISTS named)
      list(FIND defined_suites "${s}" found)
      if(found EQUAL -1)
        fail("Check names suite ${s}, which tests/storage does not define: ${cmd}")
      endif()
    endforeach()
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S3-xfkd
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S3")
  # Multi-digit numbers the docs may state: page.h (4096, 32), slotted_page.h
  # (36, 4056), user_store.h (28, 4028), (4056 - 28) / 8 = 503 and
  # network_store.h (64). The CRC32 check value 0xCBF43926 is handled apart.
  # Single digits stay allowed: slot and record sizes, -1, list ordinals.
  set(allowed 4096 32 36 4056 28 4028 503 64)

  foreach(rel README.md "${storage_readme}" "${guide2}")
    read_doc(doc "${rel}")
    if(doc STREQUAL "")
      continue()
    endif()
    # README.md only: the first block from the BEGIN marker line to the next
    # END marker line is generated from the milestone 6 raw files and checked
    # against them by D4_readmeNumbersTraceToRaw, so it is left out here. The
    # rest of README.md and the other two docs keep every ban.
    if(rel STREQUAL "README.md")
      set(gen_begin "\n<!-- BEGIN generated by tools/docs/readme_numbers.sh, do not edit by hand -->\n")
      set(gen_end "\n<!-- END generated by tools/docs/readme_numbers.sh -->\n")
      string(FIND "${doc}" "${gen_begin}" gb)
      if(NOT gb EQUAL -1)
        string(SUBSTRING "${doc}" ${gb} -1 from_begin)
        string(FIND "${from_begin}" "${gen_end}" ge)
        if(NOT ge EQUAL -1)
          string(LENGTH "${gen_end}" gelen)
          math(EXPR tail_at "${gb} + ${ge} + ${gelen}")
          string(SUBSTRING "${doc}" 0 ${gb} head)
          string(SUBSTRING "${doc}" ${tail_at} -1 tail)
          set(doc "${head}\n${tail}")
        endif()
      endif()
    endif()
    string(TOLOWER "${doc}" low)

    # Measured timings, sizes in units, ratios, percentages, test counts and
    # rounded values.
    set(bans_raw
      "[0-9] ?(ms|us|ns|µs|s|sec|secs|min)([^A-Za-z0-9]|$)"
      "[0-9]+/[0-9]+")
    set(bans_low
      "[0-9] ?(seconds|second|milliseconds|microseconds|nanoseconds|minutes|hours)"
      "[0-9] ?(kb|kib|mb|mib|gb|gib)([^a-z]|$)"
      "[0-9] ?(%|percent)"
      "[0-9]+(\\.[0-9]+)?x([^a-z0-9]|$)"
      "[0-9]+ (tests|test cases|unit tests|assertions|test files|test suites|suites|checks|passing|passed)"
      "(~|≈) ?[0-9]"
      "(about|roughly|approximately|around|nearly|almost|circa) [0-9]")
    foreach(re IN LISTS bans_raw)
      if(doc MATCHES "${re}")
        fail("${rel} states a measured, counted or rounded number: '${CMAKE_MATCH_0}'")
      endif()
    endforeach()
    foreach(re IN LISTS bans_low)
      if(low MATCHES "${re}")
        fail("${rel} states a measured, counted or rounded number: '${CMAKE_MATCH_0}'")
      endif()
    endforeach()

    set(t "${doc}")
    string(REGEX REPLACE "0xCBF43926u?" " " t "${t}")
    if(t MATCHES "0[xX][0-9A-Fa-f]+")
      fail("${rel} states hex value ${CMAKE_MATCH_0}, only 0xCBF43926 is allowed")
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
      if(num MATCHES "\\.")
        fail("${rel} states ${num}, which is not a design constant")
      elseif(num MATCHES "^[0-9]$")
        # single digit: allowed
      else()
        list(FIND allowed "${num}" found)
        if(found EQUAL -1)
          fail("${rel} states ${num}, which is not a design constant")
        endif()
      endif()
    endforeach()
  endforeach()

  read_doc(readme README.md)
  flatten(readme_flat "${readme}")
  string(FIND "${readme_flat}" "no performance numbers are published" at)
  if(at EQUAL -1)
    fail("README.md no longer says that no performance numbers are published")
  endif()

# ---------------------------------------------------------------------------
# M-004-S4-xfkd
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S4")
  read_doc(readme README.md)
  foreach(link "${storage_readme}" "${guide2}")
    string(FIND "${readme}" "](${link})" at)
    if(at EQUAL -1)
      fail("README.md has no markdown link to ${link}")
    endif()
    if(NOT EXISTS "${SOURCE_DIR}/${link}")
      fail("${link}, linked from README.md, does not exist")
    endif()
  endforeach()

  read_doc(storage "${storage_readme}")
  foreach(pair "README.md|readme" "${storage_readme}|storage")
    string(REPLACE "|" ";" pair "${pair}")
    list(GET pair 0 rel)
    list(GET pair 1 var)
    section(limits "${${var}}" "## Limits" 2)
    if(limits STREQUAL "")
      fail("${rel} has no '## Limits' section")
      continue()
    endif()
    flatten(flat "${limits}")
    string(FIND "${flat}" "previous store file" at)
    if(at EQUAL -1)
      fail("${rel} Limits does not name the previous store file")
    endif()
    foreach(re "fail" "interrupt" "los(e|es|t|ing)")
      if(NOT flat MATCHES "${re}")
        fail("${rel} Limits does not say a failed or interrupted store save "
          "loses the previous store file (missing '${re}')")
      endif()
    endforeach()
    if(rel STREQUAL "README.md" AND NOT flat MATCHES "milestone 3")
      fail("README.md Limits does not say the loss lasts until milestone 3")
    endif()
  endforeach()

# ---------------------------------------------------------------------------
# M-004-S5-xfkd
# ---------------------------------------------------------------------------
elseif(SCENARIO STREQUAL "S5_keep" OR SCENARIO STREQUAL "S5_names")
  # Unchanged blocks of the milestone-1 part 1 file (1-based line ranges
  # 1-14, 16, 19-60, 63-64, 68-85, 90-196, 199-374): line count and SHA-256.
  # The gaps between them are the lines M-004 may rewrite. The last block was
  # re-locked when part 4 gained the tsan CI job and lost the local proofs
  # paths. Blocks 2 and 5 (from 0) were re-locked when part 1 stopped naming the
  # removed Qt and console files; block 2 then lost a line, so the last block
  # now holds lines 203 to the end of the current file.
  set(block_lines 14 1 41 2 18 107 178)
  set(block_hash
    746c22333da5f5399685cd0944bfbc5d9064a1ceb225de039758882597c51eb7
    40e8ba8398072b16945067994ad9fc85350b3f4e3dd7b390f08e8d70b4c2afaf
    359f1cf8abfeda5ef1308ec491b91a08ab81f28ac652b273bd7aef5033302d20
    d03f92ffc71b707b1f0a9225fc94d1a7f479a7342f1ac0250c69178f46d1132a
    1125d7db7c83f2147068b65f0f50f70c62b2ba6b82d1d756448dfaa49e519fdf
    b143dc529c10a78b750195124678de3d1ecf443f1d929af0cc17623b7e059154
    4b4ed1ab262817dfd11d35b8b3876abe35a3305c5f13f40577ddf196f7cbca91)
  set(graph_readme_sha256
    7adafe7fb2ba62732c650d27535df565d182880a24c56c320f8107ee103fe9ef)

  set(path "${SOURCE_DIR}/${guide1}")
  if(NOT EXISTS "${path}")
    message(FATAL_ERROR "storage_docs_test [${SCENARIO}]: ${guide1} does not exist")
  endif()
  file(READ "${path}" raw)
  string(LENGTH "${raw}" raw_len)

  # Byte offset of the start of every line, plus the end of the file.
  string(REPLACE ";" "," safe "${raw}")
  string(REGEX MATCHALL "[^\n]*\n" lines "${safe}")
  set(offsets 0)
  set(off 0)
  foreach(l IN LISTS lines)
    string(LENGTH "${l}" len)
    math(EXPR off "${off} + ${len}")
    list(APPEND offsets ${off})
  endforeach()
  if(off LESS raw_len)
    list(APPEND offsets ${raw_len})
  endif()
  list(LENGTH offsets n_off)
  math(EXPR nlines "${n_off} - 1")

  # Sets <out> to the SHA-256 of lines [first, first+count) (0-based).
  function(range_hash out first count)
    list(GET offsets ${first} a)
    math(EXPR last "${first} + ${count}")
    list(GET offsets ${last} b)
    math(EXPR blen "${b} - ${a}")
    string(SUBSTRING "${raw}" ${a} ${blen} piece)
    string(SHA256 h "${piece}")
    set(${out} ${h} PARENT_SCOPE)
  endfunction()

  # Locate each block in order; block 1 starts at line 0 and the last block
  # ends at end of file. gap_<i> holds the 0-based [start,end) of the lines
  # between block i and block i+1.
  set(cur 0)
  set(located TRUE)
  set(i 0)
  foreach(cnt IN LISTS block_lines)
    list(GET block_hash ${i} want)
    set(hit -1)
    if(i EQUAL 0)
      math(EXPR end "${cnt}")
      if(NOT end GREATER nlines)
        range_hash(h 0 ${cnt})
        if(h STREQUAL want)
          set(hit 0)
        endif()
      endif()
    else()
      math(EXPR max_start "${nlines} - ${cnt}")
      if(NOT max_start LESS cur)
        foreach(s RANGE ${cur} ${max_start})
          range_hash(h ${s} ${cnt})
          if(h STREQUAL want)
            set(hit ${s})
            break()
          endif()
        endforeach()
      endif()
    endif()
    if(hit EQUAL -1)
      fail("${guide1}: unchanged block ${i} (${cnt} lines of the milestone-1 text) "
        "is missing or edited")
      set(located FALSE)
      break()
    endif()
    if(i GREATER 0)
      math(EXPR prev "${i} - 1")
      set(gap_${prev} ${cur} ${hit})
    endif()
    math(EXPR cur "${hit} + ${cnt}")
    math(EXPR i "${i} + 1")
  endforeach()
  if(located AND NOT cur EQUAL nlines)
    fail("${guide1}: lines after the last milestone-1 block were added")
  endif()

  if(SCENARIO STREQUAL "S5_keep")
    file(SHA256 "${SOURCE_DIR}/src/graph/README.md" graph_sha)
    if(NOT graph_sha STREQUAL graph_readme_sha256)
      fail("src/graph/README.md has SHA-256 ${graph_sha}, expected ${graph_readme_sha256}")
    endif()
  elseif(located)
    # Required names per rewritable gap: 0 = line 15, 1 = lines 17-18,
    # 2 = lines 61-62, 3 = lines 65-67, 4 = lines 86-89, 5 = lines 197-198.
    set(need_0 "src/storage" "src/db" "src/graph" "milestone 2" "part 2")
    set(need_1 "tests/cmakelists.txt" "tests/storage" "graphstore_storage_tests")
    set(need_2 "graphstore_graph" "graphstore_storage[^_]" "graphstore_db"
               "[^_]graphstore_tests" "graphstore_storage_tests")
    set(need_3 "[^_]graphstore_tests" "graphstore_storage_tests")
    set(need_4 "--target graphstore_graph graphstore_storage graphstore_db")
    set(need_5 "tests/storage/cmakelists.txt" "gtest_discover_tests")
    foreach(g RANGE 0 5)
      list(GET gap_${g} 0 gs)
      list(GET gap_${g} 1 ge)
      math(EXPR gc "${ge} - ${gs}")
      list(GET offsets ${gs} a)
      list(GET offsets ${ge} b)
      math(EXPR glen "${b} - ${a}")
      string(SUBSTRING "${raw}" ${a} ${glen} piece)
      flatten(flat "${piece}")
      string(REPLACE "`" "" flat "${flat}")
      foreach(re IN LISTS need_${g})
        if(NOT flat MATCHES "${re}")
          fail("${guide1}: rewritten lines of gap ${g} (${gc} lines) do not "
            "match '${re}'")
        endif()
      endforeach()
    endforeach()
  endif()

else()
  message(FATAL_ERROR "storage_docs_test: unknown SCENARIO '${SCENARIO}'")
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "storage_docs_test [${SCENARIO}]: ${failures} failure(s)")
endif()
message(STATUS "storage_docs_test [${SCENARIO}]: passed")
