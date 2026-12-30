# Documentation and raw-file checks for milestones 9 to 12. Each M9_docs_*
# test runs docs_test.cmake for one scenario id against the source tree.

function(graphstore_m9_m12_docs_test name scenario)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCENARIO=${scenario}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/docs_test.cmake
  )
endfunction()

# M-001-S8-dpvz normal: README Roadmap item 9 is done and links
# docs/measurements-m9-m12.md; README Limits keeps the four not-included word
# sets each on one line and exactly one item with no, networking, TLS and
# authentication; every multi-digit number of docs/measurements-m9-m12.md is
# a whole number in an m9..m12 raw file it names, and no raw file line holds
# an absolute or home-dir path.
graphstore_m9_m12_docs_test(M9_docs_S8_M-001-S8-dpvz_roadmapLimitsNumbers M-001-S8-dpvz)
