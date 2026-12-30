# cmake -P script behind the M9_docs_* ctest tests (milestones 9 to 12 docs
# and their raw files).
#   -DSOURCE_DIR=<repo root>
#   -DSCENARIO=<scenario id>
# Scenarios:
#   M-001-S8-dpvz   README Roadmap item 9 '(done)' linking
#                   docs/measurements-m9-m12.md; README Limits keeps the four
#                   not-included word sets (no networking, no query language,
#                   no replication, no multi-step transactions) each on one
#                   line and exactly one item holding no, networking, TLS and
#                   authentication; docs/measurements-m9-m12.md exists, names
#                   m9-hardening.txt, every m9..m12 raw file it names exists,
#                   every number of two or more digits in it is a whole number
#                   in one of those raw files, and no raw file line holds an
#                   absolute or home-dir path.
# The section and bullet_items helpers follow
# tests/server_tools/server_docs_test.cmake.

cmake_minimum_required(VERSION 3.20)

foreach(var SOURCE_DIR SCENARIO)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "docs_m9_m12: -D${var}=... is required")
  endif()
endforeach()

set(failures 0)
set(measurements "docs/measurements-m9-m12.md")

# Split so this file holds no home-dir or proofs path itself.
set(home_users "/Use")
string(APPEND home_users "rs/")
set(home_linux "/ho")
string(APPEND home_linux "me/")
set(proofs_path "cos/pro")
string(APPEND proofs_path "ofs")

macro(fail detail)
  message(SEND_ERROR "docs_m9_m12 [${SCENARIO}]: ${detail}")
  math(EXPR failures "${failures} + 1")
endmacro()

# Reads <rel> under SOURCE_DIR into <var> with a leading newline (so "\n#"
# matches a heading on line 1) and ';' replaced by ','. A missing file is a
# failure and yields "".
macro(read_doc var rel)
  if(EXISTS "${SOURCE_DIR}/${rel}" AND NOT IS_DIRECTORY "${SOURCE_DIR}/${rel}")
    file(READ "${SOURCE_DIR}/${rel}" _raw)
    string(REPLACE ";" "," _raw "${_raw}")
    set(${var} "\n${_raw}")
  else()
    fail("${rel} does not exist")
    set(${var} "")
  endif()
endmacro()

# Sets <out> to the text after the first line equal to <heading> up to the
# next '## ' heading; "" when absent.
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

# Sets <out> to the '- ' items of <text>, continuation lines joined with one
# space, lower-cased.
function(bullet_items out text)
  string(REGEX MATCHALL "[^\n]+" lines "${text}")
  set(items "")
  set(cur "")
  foreach(l IN LISTS lines)
    if(l MATCHES "^- ")
      if(NOT cur STREQUAL "")
        list(APPEND items "${cur}")
      endif()
      set(cur "${l}")
    elseif(l MATCHES "^[ \t]+[^ \t]" AND NOT cur STREQUAL "")
      string(STRIP "${l}" s)
      string(APPEND cur " ${s}")
    endif()
  endforeach()
  if(NOT cur STREQUAL "")
    list(APPEND items "${cur}")
  endif()
  string(TOLOWER "${items}" items)
  set(${out} "${items}" PARENT_SCOPE)
endfunction()

# Sets <out> TRUE when <text> holds every word of the ';' list <words> as a
# whole word.
function(has_words out text words)
  set(all TRUE)
  foreach(w IN LISTS words)
    if(NOT text MATCHES "(^|[^a-z0-9-])${w}([^a-z0-9-]|$)")
      set(all FALSE)
    endif()
  endforeach()
  set(${out} ${all} PARENT_SCOPE)
endfunction()

# ---------------------------------------------------------------------------
# M-001-S8-dpvz
# ---------------------------------------------------------------------------
if(SCENARIO STREQUAL "M-001-S8-dpvz")
  read_doc(readme README.md)

  # Roadmap item 9 done, linking the m9..m12 measurements.
  section(roadmap "${readme}" "## Roadmap")
  if(NOT roadmap MATCHES "\n9\\. [^\n]*\\(done\\)")
    fail("README.md '## Roadmap' holds no '9. ... (done)' item")
  else()
    string(FIND "${roadmap}" "\n9. " i9)
    string(SUBSTRING "${roadmap}" ${i9} -1 item9)
    string(SUBSTRING "${item9}" 1 -1 item9)
    string(REGEX REPLACE "\n[0-9]+\\. .*" "" item9 "${item9}")
    string(FIND "${item9}" "](docs/measurements-m9-m12.md)" at)
    if(at EQUAL -1)
      fail("README.md Roadmap item 9 has no link '](docs/measurements-m9-m12.md)'")
    endif()
  endif()

  # Limits: the four not-included word sets each stay on one line, and one
  # item holds no, networking, TLS and authentication.
  section(limits "${readme}" "## Limits")
  if(limits STREQUAL "")
    fail("README.md has no '## Limits' section")
  endif()
  string(TOLOWER "${limits}" limits_low)
  string(REGEX MATCHALL "[^\n]+" limit_lines "${limits_low}")
  foreach(phrase "no networking" "no query language" "no replication"
                 "no multi-step transactions")
    string(REPLACE " " ";" words "${phrase}")
    set(hit FALSE)
    foreach(l IN LISTS limit_lines)
      has_words(all "${l}" "${words}")
      if(all)
        set(hit TRUE)
      endif()
    endforeach()
    if(NOT hit)
      fail("README.md Limits has no line holding every word of '${phrase}'")
    endif()
  endforeach()
  bullet_items(items "${limits}")
  set(net_items 0)
  foreach(it IN LISTS items)
    has_words(all "${it}" "no;networking;tls;authentication")
    if(all)
      math(EXPR net_items "${net_items} + 1")
    endif()
  endforeach()
  if(NOT net_items EQUAL 1)
    fail("README.md '## Limits' holds ${net_items} items with the words no, networking, TLS and authentication, expected 1")
  endif()

  # Every multi-digit number of the measurements doc traces to a named
  # m9..m12 raw file.
  read_doc(doc "${measurements}")
  if(NOT doc STREQUAL "")
    string(REGEX MATCHALL "m(9|1[0-2])-[A-Za-z0-9_-]+\\.txt" named "${doc}")
    list(REMOVE_DUPLICATES named)
    list(FIND named "m9-hardening.txt" has_m9)
    if(has_m9 EQUAL -1)
      fail("${measurements} does not name m9-hardening.txt")
    endif()
    set(raw_numbers "")
    foreach(name IN LISTS named)
      set(rel "docs/measurements/${name}")
      if(NOT EXISTS "${SOURCE_DIR}/${rel}" OR IS_DIRECTORY "${SOURCE_DIR}/${rel}")
        fail("${measurements} names ${rel}, which does not exist")
        continue()
      endif()
      file(READ "${SOURCE_DIR}/${rel}" raw)
      string(REPLACE ";" "," raw "${raw}")
      string(REGEX MATCHALL "[0-9]+" nums "${raw}")
      list(APPEND raw_numbers ${nums})
      string(REGEX MATCHALL "[^\n]+" raw_lines "${raw}")
      set(lineno 0)
      foreach(l IN LISTS raw_lines)
        math(EXPR lineno "${lineno} + 1")
        string(FIND "${l}" "${home_users}" a)
        string(FIND "${l}" "${home_linux}" b)
        string(FIND "${l}" "${proofs_path}" c)
        if(NOT a EQUAL -1 OR NOT b EQUAL -1 OR NOT c EQUAL -1
           OR l MATCHES "(^|[ \t=:'\"(,])(/|~/)[A-Za-z0-9_.]")
          fail("${rel}:${lineno} holds an absolute or home-dir path: ${l}")
        endif()
      endforeach()
    endforeach()
    list(REMOVE_DUPLICATES raw_numbers)
    # Digits inside a name (m12, x86_64, M9) are not numbers of the doc.
    string(REGEX REPLACE "[A-Za-z_][A-Za-z0-9_]*" " " doc_plain "${doc}")
    string(REGEX MATCHALL "[0-9]+" doc_numbers "${doc_plain}")
    set(untraced "")
    foreach(num IN LISTS doc_numbers)
      if(num MATCHES "^[0-9][0-9]+$")
        list(FIND raw_numbers "${num}" found)
        list(FIND untraced "${num}" listed)
        if(found EQUAL -1 AND listed EQUAL -1)
          list(APPEND untraced "${num}")
        endif()
      endif()
    endforeach()
    foreach(num IN LISTS untraced)
      fail("${measurements} number ${num} is in none of its named m9..m12 raw files")
    endforeach()
  endif()

else()
  message(FATAL_ERROR "docs_m9_m12: unknown SCENARIO '${SCENARIO}'")
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "docs_m9_m12 [${SCENARIO}]: ${failures} check(s) failed")
endif()
message(STATUS "docs_m9_m12 [${SCENARIO}]: all checks passed")
