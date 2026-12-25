# M-002-S3-yrcj, M-002-S8-yrcj: tools/ci/check_std_only.sh accepts standard,
# allow-listed OS and resolvable project includes and rejects everything else.
add_test(NAME check_std_only
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/check_std_only_work
    -P ${CMAKE_CURRENT_SOURCE_DIR}/check_std_only_test.cmake
)
