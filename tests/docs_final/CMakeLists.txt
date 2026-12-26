# Documentation checks for milestone 6 (M-004). Each test runs
# final_docs_test.cmake for one scenario against the source tree.

function(graphstore_final_docs_test name scenario)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCENARIO=${scenario}
      ${ARGN}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/final_docs_test.cmake
  )
endfunction()

# M-004-S1-nqlr: study guide part 6 has its title and 3 parts with the five
# sections, 5 answered interview questions and 3 exercises with a Check each.
graphstore_final_docs_test(M_004_S1_sxcl_part6Structure S1)

# M-004-S2-nqlr: README.md states GraphStore: What it is, Architecture with a
# fenced diagram, Quickstart running graphstore shell, Command-line tool,
# Design choices, Numbers linking every m6 raw file, Roadmap item 6 done,
# the Qt and suggestions/distance Limits lines and a More link to part 6.
graphstore_final_docs_test(M_004_S2_sxcl_readmeStatesGraphStore S2)

# M-004-S3-nqlr: study guide parts 1 to 6 pass the structure checker (4 parts
# in parts 1 to 4, 3 in parts 5 and 6).
graphstore_final_docs_test(M_004_S3_sxcl_allPartsMeetFormat S3)

# M-004-S4-nqlr: every part 6 Check command builds with -j2 and runs a
# milestone 6 ctest name or a CliCommands or CliProperty gtest filter.
graphstore_final_docs_test(M_004_S4_sxcl_part6ChecksRunM6Tests S4)

# M-004-S5-nqlr: the part 6 checker on a generated guide reports exactly the
# missing third Check line and the -j4 first Check.
graphstore_final_docs_test(M_004_S5_sxcl_guideCheckerReportsDefects S5
  -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/s5)

# M-004-S6-nqlr: the README checker on a generated README reports exactly the
# missing m6-graph-small.txt link and the missing Roadmap '6. ... (done)'.
graphstore_final_docs_test(M_004_S6_sxcl_readmeCheckerReportsDefects S6
  -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/s6)

# M-004-S8-nqlr: every number of two or more digits in part 6 is a design
# constant or a whole number of an m6 raw file; a generated part 6 holding
# 7654321 is reported as exactly that number.
graphstore_final_docs_test(M_004_S8_sxcl_part6NumbersTraced S8
  -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/s8)

# M-004-S7-nqlr (keep): the 23 leaf ctests of the locked docs tests
# (storage_docs, wal_docs, index_docs, concurrency_docs) pass on the
# rewritten README.md. The meta keep tests M_004_S7_jjoa_bplx_* and
# M-004-S7-dsru_* stay out so nesting stays two deep; RUN_SERIAL keeps the
# nested run from sharing work dirs with a parallel run of the same tests.
add_test(NAME M_004_S7_sxcl_lockedDocsTestsPass
  COMMAND sh -c [=[
"$1" --test-dir "$2" -R '^(M_004_S[0-9]+_(xfkd|rzxd)_|M_004_S[1-6]_jjoa_|M-004-S[1-6]-dsru_)' --no-tests=error --output-on-failure > "$3.txt" 2>&1
rc=$?
cat "$3.txt"
[ "$rc" -eq 0 ] || { echo "FAIL locked docs ctests exit $rc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 23$' "$3.txt" || { echo "FAIL not 23 of 23 locked docs ctests passed"; exit 1; }
echo "M_004_S7_sxcl PASS"
]=] sh
    ${CMAKE_CTEST_COMMAND}
    ${CMAKE_BINARY_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/M_004_S7_sxcl_lockedDocsTestsPass
)
set_tests_properties(M_004_S7_sxcl_lockedDocsTestsPass PROPERTIES
  TIMEOUT 600
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M_004_S7_sxcl PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")
