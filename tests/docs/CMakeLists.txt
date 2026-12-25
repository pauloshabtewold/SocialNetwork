# Documentation checks for milestone 2 (M-004). Each test runs
# storage_docs_test.cmake for one scenario against the source tree.

function(graphstore_docs_test name scenario)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCENARIO=${scenario}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/storage_docs_test.cmake
  )
endfunction()

# M-004-S1-xfkd: study guide part 2 has 4 parts with the five sections, 5
# answered interview questions and 3 exercises with a Check command each.
graphstore_docs_test(M_004_S1_xfkd_studyGuidePart2Structure S1)

# M-004-S2-xfkd: every Check command builds with -j2 and runs ctest -R or
# graphstore_storage_tests --gtest_filter on an existing storage suite.
graphstore_docs_test(M_004_S2_xfkd_checkCommandsRunStorageSuites S2)

# M-004-S3-xfkd: the storage docs state only design constants and 0xCBF43926.
graphstore_docs_test(M_004_S3_xfkd_docsStateOnlyDesignConstants S3)

# M-004-S4-xfkd: README links both storage docs, and the README and storage
# README Limits say a failed or interrupted store save loses the previous file.
graphstore_docs_test(M_004_S4_xfkd_readmeLinksAndStoreSaveLimit S4)

# M-004-S5-xfkd (keep): part 1 keeps every line outside 15, 17-18, 61-62,
# 65-67, 86-89 and 197-198, and src/graph/README.md is byte-unchanged.
graphstore_docs_test(M_004_S5_xfkd_part1OtherLinesUnchanged S5_keep)

# M-004-S5-xfkd: those part 1 lines name graphstore_storage, graphstore_db,
# graphstore_storage_tests and tests/storage.
graphstore_docs_test(M_004_S5_xfkd_part1NamesStorageTargets S5_names)
