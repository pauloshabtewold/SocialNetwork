# Documentation checks for the milestone 6 measurements (M-003). Each test
# runs measure_docs_test.cmake for one scenario against the source tree.

function(graphstore_measure_docs_test name scenario)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCENARIO=${scenario}
      ${ARGN}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/measure_docs_test.cmake
  )
endfunction()

# M-003-S1-nqlr: docs/measurements.md names each of the eight m6 raw files and
# each exists with a first line 'args' equal to the documented command.
graphstore_measure_docs_test(M_003_S1_sxcl_rawFilesNamedAndArgs S1)

# M-003-S2-nqlr: the m6 raw files hold the line counts and fixed fields of
# the documented run.
graphstore_measure_docs_test(M_003_S2_sxcl_rawFilesHoldTheRuns S2)

# M-003-S3-nqlr: every m6 raw file with info lines reads build_type=Release,
# sanitizers=none and ndebug=yes; the compiler info line is not checked.
graphstore_measure_docs_test(M_003_S3_sxcl_releaseBuildOnly S3)

# M-003-S4-nqlr: the eleven milestone 3 to 5 sections and the m3, m4 and m5
# raw files keep their milestone 5 SHA-256.
graphstore_measure_docs_test(M_003_S4_sxcl_earlierSectionsKept S4)

# M-003-S5-nqlr: the M6 trace check reports exactly the untraced number of a
# generated tree, the Summary row check exactly its two swapped rows, and the
# real document has thirty Summary rows and nothing reported.
graphstore_measure_docs_test(M_003_S5_sxcl_traceCheckerReports S5
  -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/s5)

# M-003-S7-nqlr: no tracked home-dir path (except the locked proofs_path
# line), suppression file or suppressions option; a generated repo with one
# such path is reported as exactly that file.
graphstore_measure_docs_test(M_003_S7_sxcl_noLocalPathsOrSuppressions S7
  -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/s7)

# M-003-S6-nqlr (keep): the three locked measurements docs ctests pass on the
# docs/measurements.md that holds the milestone 6 sections. RUN_SERIAL keeps
# them from sharing work dirs with a parallel run of the same tests.
add_test(NAME M_003_S6_sxcl_lockedMeasureDocsTestsPass
  COMMAND sh -c [=[
"$1" --test-dir "$2" -R '^(M_004_S3_rzxd_measurementsTraceToRaw|M_004_S4_jjoa_bplx_measurementsRawFiles|M-004-S4-dsru_measurementsRawFiles)$' --no-tests=error --output-on-failure > "$3.txt" 2>&1
rc=$?
cat "$3.txt"
[ "$rc" -eq 0 ] || { echo "FAIL locked measurements docs ctests exit $rc"; exit 1; }
grep -qE '^100% tests passed(, 0 tests failed)? out of 3$' "$3.txt" || { echo "FAIL not 3 of 3 locked measurements docs ctests passed"; exit 1; }
echo "M_003_S6_sxcl PASS"
]=] sh
    ${CMAKE_CTEST_COMMAND}
    ${CMAKE_BINARY_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/M_003_S6_sxcl_lockedMeasureDocsTestsPass
)
set_tests_properties(M_003_S6_sxcl_lockedMeasureDocsTestsPass PROPERTIES
  TIMEOUT 300
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M_003_S6_sxcl PASS"
  FAIL_REGULAR_EXPRESSION "FAIL")
