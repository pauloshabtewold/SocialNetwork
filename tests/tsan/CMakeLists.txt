# ThreadSanitizer canary and its registration check.
#
# M-002-S3-dsru: under GRAPHSTORE_SANITIZE=thread, tsan_canary commits one data
# race and passes only when its output holds the ThreadSanitizer report.
# halt_on_error=1 stops at the first report; abort_on_error=0 makes TSan exit
# non-zero instead of raising SIGABRT. PASS_REGULAR_EXPRESSION ignores the
# exit code, so the output alone decides.
if("thread" IN_LIST GRAPHSTORE_SANITIZE)
  add_executable(tsan_canary tsan_canary.cpp)
  add_test(NAME M_002_S3_dsru_tsan_canary COMMAND tsan_canary)
  set_tests_properties(M_002_S3_dsru_tsan_canary PROPERTIES
    ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:abort_on_error=0"
    PASS_REGULAR_EXPRESSION "WARNING: ThreadSanitizer: data race"
    TIMEOUT 120
  )
endif()

# M-002-S5-dsru: ctest -N lists tsan_canary exactly when the configured
# GRAPHSTORE_SANITIZE list holds thread, and lists nothing for TSan otherwise.
if("thread" IN_LIST GRAPHSTORE_SANITIZE)
  set(graphstore_expect_tsan 1)
else()
  set(graphstore_expect_tsan 0)
endif()
add_test(NAME M_002_S5_dsru_tsanCanaryListedExactlyWhenThreadSanitize
  COMMAND sh -c [=[
listing=$("$1" --test-dir "$2" -N) || { echo "FAIL ctest -N exited non-zero"; exit 1; }
if printf '%s\n' "$listing" | grep -Eq 'Test +#[0-9]+: .*tsan_canary$'; then
  listed=1
else
  listed=0
fi
if [ "$listed" != "$3" ]; then
  echo "FAIL tsan_canary listed=$listed, expected $3 for GRAPHSTORE_SANITIZE=$4"
  printf '%s\n' "$listing"
  exit 1
fi
echo "M-002-S5-dsru PASS listed=$listed"
]=] sh ${CMAKE_CTEST_COMMAND} ${CMAKE_BINARY_DIR} ${graphstore_expect_tsan} "${GRAPHSTORE_SANITIZE}"
)
set_tests_properties(M_002_S5_dsru_tsanCanaryListedExactlyWhenThreadSanitize PROPERTIES
  PASS_REGULAR_EXPRESSION "M-002-S5-dsru PASS"
  FAIL_REGULAR_EXPRESSION "FAIL"
  TIMEOUT 120)

# M-002-S7-dsru: durable_network_test.cpp and the network() callers in
# tools/crash keep their bytes, the DurableNetwork suite in that file passes,
# and M_003_S4_rzxd_graphSourcesUnchanged's check passes.
add_test(NAME M_002_S7_dsru_durableNetworkTestAndGraphSourcesUnchanged
  COMMAND sh -c [=[
"$1" -DSOURCE_DIR="$2" -P "$2/tests/tsan/durable_network_sources_unchanged.cmake" \
  || { echo "FAIL durable_network_test.cpp or tools/crash changed"; exit 1; }
"$1" -DSOURCE_DIR="$2" -P "$2/tests/storage/graph_sources_unchanged.cmake" \
  || { echo "FAIL M_003_S4_rzxd_graphSourcesUnchanged check"; exit 1; }
"$3" --gtest_filter='DurableNetwork.*' --gtest_brief=1 \
  || { echo "FAIL DurableNetwork suite"; exit 1; }
echo "M-002-S7-dsru PASS"
]=] sh ${CMAKE_COMMAND} ${PROJECT_SOURCE_DIR} $<TARGET_FILE:graphstore_storage_tests>
)
set_tests_properties(M_002_S7_dsru_durableNetworkTestAndGraphSourcesUnchanged PROPERTIES
  PASS_REGULAR_EXPRESSION "M-002-S7-dsru PASS"
  FAIL_REGULAR_EXPRESSION "FAIL"
  TIMEOUT 300)
