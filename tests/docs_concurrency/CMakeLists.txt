# Documentation checks for milestone 5 (M-004). Each test runs
# concurrency_docs_test.cmake for one scenario against the source tree.

function(graphstore_concurrency_docs_test name scenario)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCENARIO=${scenario}
      ${ARGN}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/concurrency_docs_test.cmake
  )
endfunction()

# M-004-S1-dsru: study guide part 5 has its title and 3 parts with the five
# sections, 5 answered interview questions and 3 exercises with a Check each.
graphstore_concurrency_docs_test(M-004-S1-dsru_concurrencyGuideStructure S1)

# M-004-S2-dsru: every part 5 Check command builds with -j2 and runs ctest -R
# on a milestone 5 test or graphstore_storage_tests --gtest_filter on a
# milestone 5 suite.
graphstore_concurrency_docs_test(M-004-S2-dsru_concurrencyGuideChecksRunSuites S2)

# M-004-S3-dsru: README links part 5 and docs/measurements.md, marks
# milestone 5 done, has a Concurrency section and the four milestone 5
# Limits lines.
graphstore_concurrency_docs_test(M-004-S3-dsru_readmeStatesMilestone5 S3)

# M-004-S4-dsru: docs/measurements.md names the three milestone 5 raw files,
# which hold the spec's runs, and quotes the kill -9 SUMMARY line verbatim.
graphstore_concurrency_docs_test(M-004-S4-dsru_measurementsRawFiles S4)

# M-004-S5-dsru: the storage README, study guide part 2 and buffer_pool.h
# hold no sentence calling the pool or storage single-threaded.
graphstore_concurrency_docs_test(M-004-S5-dsru_noSingleThreadedSentence S5)

# M-004-S6-dsru: the part 5 checker on a generated guide reports exactly the
# missing third Check line and the -j4 first Check.
graphstore_concurrency_docs_test(M-004-S6-dsru_checkerReportsTwoDefects S6
  -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/s6)

# M-004-S7-dsru (keep): the locked tests/docs_index files hold their
# committed bytes, and the 18 ctests of storage_docs_test, wal_docs_test and
# index_docs_test pass. RUN_SERIAL keeps them from sharing work dirs with a
# parallel run of the same tests.
add_test(NAME M-004-S7-dsru_lockedDocsTestsKeepPassing
  COMMAND sh -c [=[
"$1" -DSOURCE_DIR="$4" -DSCENARIO=S7_locked -P "$5" || { echo "FAIL locked docs_index files changed"; exit 1; }
"$2" --test-dir "$3" -R '^M_004_S[0-9]+_(xfkd|rzxd|jjoa)_' --no-tests=error --output-on-failure > "$6.txt" 2>&1
rc=$?
cat "$6.txt"
[ "$rc" -eq 0 ] || { echo "FAIL locked docs ctests exit $rc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 18$' "$6.txt" || { echo "FAIL not 18 of 18 locked docs ctests passed"; exit 1; }
echo "M-004-S7-dsru PASS"
]=] sh
    ${CMAKE_COMMAND}
    ${CMAKE_CTEST_COMMAND}
    ${CMAKE_BINARY_DIR}
    ${PROJECT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/concurrency_docs_test.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/M-004-S7-dsru_lockedDocsTestsKeepPassing
)
set_tests_properties(M-004-S7-dsru_lockedDocsTestsKeepPassing PROPERTIES
  TIMEOUT 600
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M-004-S7-dsru PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")
