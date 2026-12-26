# M-001-S13-dsru: the engine sources still pass the standard-library-only
# include check with the latches in place and include no pthread.h. The
# locked storage and graph tests passing unchanged is shown by
# `ctest --test-dir build` itself.
add_test(NAME M_001_S13_dsru_checkStdOnlyPassesWithNoPthreadInclude
  COMMAND sh -c [=[
cd "$1" || { echo "FAIL cd $1"; exit 1; }
sh tools/ci/check_std_only.sh src || { echo "FAIL check_std_only.sh src"; exit 1; }
if grep -rnE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]pthread\.h[>"]' src; then
  echo "FAIL pthread.h included under src"
  exit 1
fi
echo "M-001-S13-dsru PASS"
]=] sh ${PROJECT_SOURCE_DIR}
)
set_tests_properties(M_001_S13_dsru_checkStdOnlyPassesWithNoPthreadInclude PROPERTIES
  PASS_REGULAR_EXPRESSION "M-001-S13-dsru PASS"
  FAIL_REGULAR_EXPRESSION "FAIL"
  TIMEOUT 120)
