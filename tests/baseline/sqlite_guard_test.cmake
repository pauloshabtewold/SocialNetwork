# M7_M003_S2: keeps SQLite out of the engine and every default target.
#
# cmake -DSOURCE_DIR=<repo> -DGUARDED=<t1|t2|...> -DLIBS_<t>=<l1|l2|...> -P sqlite_guard_test.cmake
#
# Fails when
#   - any LINK_LIBRARIES value passed for a guarded target matches 'sqlite'
#     in any case, or the target is passed as MISSING_TARGET;
#   - any file under src/ or tools/bench names 'sqlite3' in any case (the 3
#     stays because src/storage/page.h names SQLite's default page size in
#     prose, which is not a dependency);
#   - the root CMakeLists.txt names 'sqlite' in any case outside its
#     if(GRAPHSTORE_BASELINES) ... endif() block.
# Each failure prints a FAIL line naming the target or the file and line.
# Prints 'M7_M003_S2 PASS' when none fails.

if(NOT DEFINED SOURCE_DIR OR NOT DEFINED GUARDED)
  message("FAIL SOURCE_DIR and GUARDED are required")
  return()
endif()

set(failures 0)

# Link libraries of the guarded targets.
string(REPLACE "|" ";" guarded_targets "${GUARDED}")
foreach(target IN LISTS guarded_targets)
  if(NOT DEFINED LIBS_${target})
    message("FAIL no LINK_LIBRARIES passed for ${target}")
    math(EXPR failures "${failures} + 1")
    continue()
  endif()
  if(LIBS_${target} STREQUAL "MISSING_TARGET")
    message("FAIL target ${target} does not exist in this configure")
    math(EXPR failures "${failures} + 1")
    continue()
  endif()
  string(REPLACE "|" ";" libs "${LIBS_${target}}")
  foreach(lib IN LISTS libs)
    string(TOLOWER "${lib}" lower)
    string(FIND "${lower}" "sqlite" at)
    if(NOT at EQUAL -1)
      message("FAIL ${target} LINK_LIBRARIES names ${lib}")
      math(EXPR failures "${failures} + 1")
    endif()
  endforeach()
endforeach()

# Prints a FAIL line for each line of <content> (lowercased in <lower>)
# that holds <needle>, numbering lines from 1.
function(report_lines path lower needle)
  set(rest "${lower}")
  set(offset_lines 0)
  set(count 0)
  while(TRUE)
    string(FIND "${rest}" "${needle}" at)
    if(at EQUAL -1)
      break()
    endif()
    string(SUBSTRING "${rest}" 0 ${at} head)
    string(REGEX MATCHALL "\n" newlines "${head}")
    list(LENGTH newlines n)
    math(EXPR line_no "${offset_lines} + ${n} + 1")
    message("FAIL ${path}:${line_no} names ${needle}")
    math(EXPR count "${count} + 1")
    # Continue after the end of the reported line.
    string(SUBSTRING "${rest}" ${at} -1 tail)
    string(FIND "${tail}" "\n" eol)
    if(eol EQUAL -1)
      break()
    endif()
    math(EXPR skip "${at} + ${eol} + 1")
    string(SUBSTRING "${rest}" ${skip} -1 rest)
    math(EXPR offset_lines "${line_no}")
  endwhile()
  set(report_count ${count} PARENT_SCOPE)
endfunction()

# Files under src/ and tools/bench.
file(GLOB_RECURSE scanned LIST_DIRECTORIES false
  "${SOURCE_DIR}/src/*" "${SOURCE_DIR}/tools/bench/*")
list(LENGTH scanned scanned_count)
if(scanned_count EQUAL 0)
  message("FAIL no files found under ${SOURCE_DIR}/src or ${SOURCE_DIR}/tools/bench")
  math(EXPR failures "${failures} + 1")
endif()
foreach(path IN LISTS scanned)
  file(READ "${path}" content)
  string(TOLOWER "${content}" lower)
  string(FIND "${lower}" "sqlite3" at)
  if(NOT at EQUAL -1)
    report_lines("${path}" "${lower}" "sqlite3")
    math(EXPR failures "${failures} + ${report_count}")
  endif()
endforeach()

# Root CMakeLists.txt: 'sqlite' only inside if(GRAPHSTORE_BASELINES) ... endif().
set(root "${SOURCE_DIR}/CMakeLists.txt")
if(NOT EXISTS "${root}")
  message("FAIL no ${root}")
  math(EXPR failures "${failures} + 1")
else()
  file(READ "${root}" content)
  string(TOLOWER "${content}" lower)
  # Line-by-line walk without list splitting on ';'.
  set(rest "${lower}")
  set(line_no 0)
  set(depth 0)
  set(in_block FALSE)
  while(NOT rest STREQUAL "")
    string(FIND "${rest}" "\n" eol)
    if(eol EQUAL -1)
      set(text "${rest}")
      set(rest "")
    else()
      string(SUBSTRING "${rest}" 0 ${eol} text)
      math(EXPR next "${eol} + 1")
      string(SUBSTRING "${rest}" ${next} -1 rest)
    endif()
    math(EXPR line_no "${line_no} + 1")
    # The comment part of a line is checked too: the root file names SQLite
    # nowhere outside the block, prose included.
    if(NOT in_block)
      if(text MATCHES "^[ \t]*if[ \t]*\\([ \t]*graphstore_baselines[ \t]*\\)")
        set(in_block TRUE)
        set(depth 1)
        continue()
      endif()
      string(FIND "${text}" "sqlite" at)
      if(NOT at EQUAL -1)
        message("FAIL ${root}:${line_no} names sqlite outside if(GRAPHSTORE_BASELINES)")
        math(EXPR failures "${failures} + 1")
      endif()
    else()
      if(text MATCHES "^[ \t]*if[ \t]*\\(")
        math(EXPR depth "${depth} + 1")
      elseif(text MATCHES "^[ \t]*endif[ \t]*\\(")
        math(EXPR depth "${depth} - 1")
        if(depth EQUAL 0)
          set(in_block FALSE)
        endif()
      endif()
    endif()
  endwhile()
endif()

if(failures EQUAL 0)
  message("M7_M003_S2 PASS")
endif()
