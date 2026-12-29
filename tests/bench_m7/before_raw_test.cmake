# cmake -P script behind M7_M001_S4_M-001-S4-pnvy_beforeRawFiles.
#   -DSOURCE_DIR=<repo root>
# M-001-S4-pnvy: docs/measurements holds exactly the ten m7-before-*.txt raw
# files of the documented before run of tools/bench/m7_suite.sh:
#   - m7-before-suite.txt is the args line of that run followed by nine
#     'step <name> exit=0' lines in suite order;
#   - each step file's first line is the args line m7_suite.sh passes that
#     step's script (program and sizes; the step's workdir is any path under
#     build-release/m7meas-before);
#   - each step file holds info build_type, sanitizers and ndebug lines, and
#     every such line reads build_type=Release, sanitizers=none and
#     ndebug=yes;
#   - m7-before-lookup-time.txt holds three agree lines, each with equal=1;
#   - m7-before-warm-lookup.txt holds three 'warm engine=graphstore' lines,
#     each with data_reads=0 index_reads=0.
# Prints a FAIL line per failed check and 'M7_M001_S4 PASS' when none failed.

cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED SOURCE_DIR)
  message(FATAL_ERROR "before_raw_test: -DSOURCE_DIR=... is required")
endif()

set(failures 0)
set(raw_dir "${SOURCE_DIR}/docs/measurements")

function(fail text)
  message("FAIL ${text}")
  math(EXPR n "${failures} + 1")
  set(failures ${n} PARENT_SCOPE)
endfunction()

# The documented before run.
set(suite_args "build-release build-release/m7meas-before build-release/m7out-before --prefix m7-before --users 1000000 --friendships 5000000 --lookups 1000 --warm-lookups 100000 --thread-lookups 30000 --seed 20261225 --recovery-ops 4096 --recovery-repeats 5 --open-repeats 3 --crc-bytes 67108864 --small-users 2000 --small-friendships 10000 --queries 100 --slow-queries 10")

set(steps load lookup-time read-threads recovery-time recovery-large
          graph-large graph-small warm-lookup open-time)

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

# Counts the lines of text that match the line regex re (no anchors).
function(count_lines out re text)
  set(n 0)
  string(REPLACE "\n" ";" lines "${text}")
  foreach(l IN LISTS lines)
    if(l MATCHES "^${re}$")
      math(EXPR n "${n} + 1")
    endif()
  endforeach()
  set(${out} ${n} PARENT_SCOPE)
endfunction()

# The ten files, and no other m7-before file.
set(want_files m7-before-suite.txt)
foreach(s IN LISTS steps)
  list(APPEND want_files "m7-before-${s}.txt")
endforeach()
file(GLOB found RELATIVE "${raw_dir}" "${raw_dir}/m7-before-*.txt")
list(SORT found)
set(sorted_want ${want_files})
list(SORT sorted_want)
if(NOT found STREQUAL sorted_want)
  fail("docs/measurements m7-before files are '${found}', want the ten files '${sorted_want}'")
endif()

# The suite file.
set(suite_file "${raw_dir}/m7-before-suite.txt")
if(EXISTS "${suite_file}")
  file(READ "${suite_file}" suite)
  string(REGEX REPLACE "\n+$" "" suite "${suite}")
  set(want_suite "args ${suite_args}")
  foreach(s IN LISTS steps)
    string(APPEND want_suite "\nstep ${s} exit=0")
  endforeach()
  if(NOT suite STREQUAL want_suite)
    fail("docs/measurements/m7-before-suite.txt is not the documented args line followed by the nine 'step <name> exit=0' lines in suite order")
  endif()
else()
  fail("no docs/measurements/m7-before-suite.txt")
endif()

# The step files.
foreach(entry IN LISTS step_args)
  string(REPLACE "|" ";" parts "${entry}")
  list(GET parts 0 step)
  list(GET parts 1 program)
  list(GET parts 2 tail)
  set(name "m7-before-${step}.txt")
  set(path "${raw_dir}/${name}")
  if(NOT EXISTS "${path}")
    fail("no docs/measurements/${name}")
    continue()
  endif()
  file(READ "${path}" raw)
  string(REGEX MATCH "^[^\n]*" first "${raw}")
  set(want_re "^args ${program} build-release/m7meas-before/[^ ]+ ${tail}$")
  if(NOT first MATCHES "${want_re}")
    fail("docs/measurements/${name} first line '${first}' is not 'args ${program} build-release/m7meas-before/<workdir> ${tail}'")
  endif()
  foreach(pair "build_type|Release" "sanitizers|none" "ndebug|yes")
    string(REPLACE "|" ";" kv "${pair}")
    list(GET kv 0 key)
    list(GET kv 1 value)
    count_lines(all "info ${key}=[^\n]*" "${raw}")
    count_lines(good "info ${key}=${value}" "${raw}")
    if(all EQUAL 0)
      fail("docs/measurements/${name} has no 'info ${key}=' line")
    elseif(NOT all EQUAL good)
      fail("docs/measurements/${name} has an 'info ${key}=' line that is not 'info ${key}=${value}'")
    endif()
  endforeach()
endforeach()

# The lookup-time agree lines.
set(path "${raw_dir}/m7-before-lookup-time.txt")
if(EXISTS "${path}")
  file(READ "${path}" raw)
  count_lines(all "agree [^\n]*" "${raw}")
  count_lines(good "agree kind=(findUser|friendsOf|isFriend) equal=1" "${raw}")
  if(NOT all EQUAL 3 OR NOT good EQUAL 3)
    fail("docs/measurements/m7-before-lookup-time.txt holds ${all} agree lines, ${good} with equal=1; want 3 and 3")
  endif()
endif()

# The warm-lookup graphstore warm lines.
set(path "${raw_dir}/m7-before-warm-lookup.txt")
if(EXISTS "${path}")
  file(READ "${path}" raw)
  count_lines(all "warm engine=graphstore [^\n]*" "${raw}")
  count_lines(good "warm engine=graphstore kind=[A-Za-z]+ [^\n]* data_reads=0 index_reads=0 [^\n]*" "${raw}")
  if(NOT all EQUAL 3 OR NOT good EQUAL 3)
    fail("docs/measurements/m7-before-warm-lookup.txt holds ${all} 'warm engine=graphstore' lines, ${good} with data_reads=0 index_reads=0; want 3 and 3")
  endif()
endif()

if(failures GREATER 0)
  message(FATAL_ERROR "M7_M001_S4 ${failures} check(s) failed")
endif()
message("M7_M001_S4 PASS")
