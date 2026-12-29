# D4: the README numbers block equals the output of
# tools/docs/readme_numbers.sh, and each of its table values is the named
# field of the one line of its milestone 7 raw file that starts with the named
# line text, on the rows of the docs/measurements.md milestone 7 summary.
add_test(NAME D4_readmeNumbersTraceToRaw
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/d4
    -P ${CMAKE_CURRENT_SOURCE_DIR}/readme_numbers_test.cmake
)

# D4: readme_numbers.sh --write exits nonzero and leaves README.md unchanged
# for any marker layout other than one BEGIN line followed by one END line,
# and puts the block in place on that layout.
add_test(NAME D4_readmeNumbersWriteRefusesBadMarkers
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/d4_write
    -P ${CMAKE_CURRENT_SOURCE_DIR}/readme_numbers_write_test.cmake
)
