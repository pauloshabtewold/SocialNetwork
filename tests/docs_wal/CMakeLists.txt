# Documentation checks for milestone 3 (M-004). Each test runs
# wal_docs_test.cmake for one scenario against the source tree.

function(graphstore_wal_docs_test name scenario)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCENARIO=${scenario}
      ${ARGN}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/wal_docs_test.cmake
  )
endfunction()

# M-004-S1-rzxd: study guide part 3 has its title and 4 parts with the five
# sections, 5 answered interview questions and 3 exercises with a Check each.
graphstore_wal_docs_test(M_004_S1_rzxd_walGuideStructure S1)

# M-004-S2-rzxd: every Check command builds with -j2 and runs ctest -R or
# graphstore_storage_tests --gtest_filter on a milestone 3 suite or a
# tests/crash test.
graphstore_wal_docs_test(M_004_S2_rzxd_walGuideChecksRunSuites S2)

# M-004-S3-rzxd: README links docs/measurements.md and part 3, and every
# number of two or more digits in docs/measurements.md is in a named raw file.
graphstore_wal_docs_test(M_004_S3_rzxd_measurementsTraceToRaw S3)

# M-004-S4-rzxd: README Limits, Persistence and Roadmap state milestone 3.
graphstore_wal_docs_test(M_004_S4_rzxd_readmeStatesMilestone3 S4)

# M-004-S5-rzxd (keep): no new test; the six locked tests/docs tests selected
# by ctest -R 'M_004_S[0-9]+_xfkd_' keep passing with tests/docs unchanged.

# M-004-S6-rzxd: the S3 trace check on a generated tree reports exactly 4097
# as untraced (9 is one digit, 12 is traced, 40970 does not trace 4097).
graphstore_wal_docs_test(M_004_S6_rzxd_untracedNumberBoundary S6
  -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/s6)
