# Documentation checks for milestone 4 (M-004). Each test runs
# index_docs_test.cmake for one scenario against the source tree.

function(graphstore_index_docs_test name scenario)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCENARIO=${scenario}
      ${ARGN}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/index_docs_test.cmake
  )
endfunction()

# M-004-S1-jjoa: study guide part 4 has its title and 4 parts with the five
# sections, 5 answered interview questions and 3 exercises with a Check each.
graphstore_index_docs_test(M_004_S1_jjoa_bplx_indexGuideStructure S1)

# M-004-S2-jjoa: every part 4 Check command builds with -j2 and runs ctest -R
# or graphstore_storage_tests --gtest_filter on a milestone 4 suite or a
# tests/index_tools test.
graphstore_index_docs_test(M_004_S2_jjoa_bplx_indexGuideChecksRunSuites S2)

# M-004-S3-jjoa: README links part 4 and docs/measurements.md, marks
# milestone 4 done, and Persistence and Limits state the .idx file, its
# rebuild, never-merged leaves and the kMaxIndexHeight cap.
graphstore_index_docs_test(M_004_S3_jjoa_bplx_readmeStatesMilestone4 S3)

# M-004-S4-jjoa: docs/measurements.md names the three milestone 4 raw files,
# which hold the spec's runs: 6 lookup and 3 agree lines with equal=1, and
# 100 round lines with index=ok and SUMMARY rounds=100.
graphstore_index_docs_test(M_004_S4_jjoa_bplx_measurementsRawFiles S4)

# M-004-S5-jjoa: the part 4 checker on a generated guide reports exactly the
# missing third Check line and the -j4 first Check.
graphstore_index_docs_test(M_004_S5_jjoa_bplx_checkerReportsTwoDefects S5
  -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/s5)

# M-004-S6-jjoa: no tracked file holds the proofs directory path.
graphstore_index_docs_test(M_004_S6_jjoa_bplx_noProofsPathTracked S6)

# M-004-S7-jjoa (keep): the locked tests/docs and tests/docs_wal files hold
# their committed bytes, and their 11 ctests pass. RUN_SERIAL keeps them from
# sharing work dirs with a parallel run of the same tests.
add_test(NAME M_004_S7_jjoa_bplx_lockedDocsTestsKeepPassing
  COMMAND sh -c [=[
"$1" -DSOURCE_DIR="$4" -DSCENARIO=S7_locked -P "$5" || { echo "FAIL locked docs files changed"; exit 1; }
"$2" --test-dir "$3" -R '^M_004_S[0-9]+_(xfkd|rzxd)_' --no-tests=error --output-on-failure > "$6.txt" 2>&1
rc=$?
cat "$6.txt"
[ "$rc" -eq 0 ] || { echo "FAIL locked docs ctests exit $rc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 11$' "$6.txt" || { echo "FAIL not 11 of 11 locked docs ctests passed"; exit 1; }
echo "M-004-S7-jjoa PASS"
]=] sh
    ${CMAKE_COMMAND}
    ${CMAKE_CTEST_COMMAND}
    ${CMAKE_BINARY_DIR}
    ${PROJECT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/index_docs_test.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/M_004_S7_jjoa_bplx_lockedDocsTestsKeepPassing
)
set_tests_properties(M_004_S7_jjoa_bplx_lockedDocsTestsKeepPassing PROPERTIES
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M-004-S7-jjoa PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")
