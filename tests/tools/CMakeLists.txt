# M-002-S3-yrcj, M-002-S8-yrcj: tools/ci/check_std_only.sh accepts standard,
# allow-listed OS and resolvable project includes and rejects everything else.
add_test(NAME check_std_only
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/check_std_only_work
    -P ${CMAKE_CURRENT_SOURCE_DIR}/check_std_only_test.cmake
)

# M-002-S8-yrcj: a quoted include that resolves outside the checked root, by
# ".." or by an absolute path, is rejected even when the file exists.
add_test(NAME M_002_S8_yrcj_check_std_only_rejects_root_escape
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/check_std_only_escape_work
    -P ${CMAKE_CURRENT_SOURCE_DIR}/check_std_only_escape_test.cmake
)
