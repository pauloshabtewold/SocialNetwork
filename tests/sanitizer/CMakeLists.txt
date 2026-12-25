# Sanitizer canaries prove the instrumentation from GRAPHSTORE_SANITIZE is
# live: each executable commits one defect and must die with a sanitizer
# report. WILL_FAIL makes ctest count that non-zero exit as a pass.
#
# M-002-S5-yrcj: with GRAPHSTORE_SANITIZE empty nothing is registered here.
# M-002-S7-yrcj: with GRAPHSTORE_SANITIZE=address only asan_canary is
#                registered, never ubsan_canary.
#
# ctest treats a death by signal as a failure even under WILL_FAIL, so each
# canary runs with abort_on_error=0: the sanitizer still prints its report and
# exits non-zero instead of raising SIGABRT (macOS defaults to abort, and the
# CI job exports ASAN_OPTIONS with abort_on_error=1).
set(GRAPHSTORE_CANARY_ENV
  "ASAN_OPTIONS=abort_on_error=0"
  "UBSAN_OPTIONS=abort_on_error=0:halt_on_error=1:print_stacktrace=1"
)

# M-002-S2-yrcj
if("address" IN_LIST GRAPHSTORE_SANITIZE)
  add_executable(asan_canary asan_canary.cpp)
  add_test(NAME asan_canary COMMAND asan_canary)
  set_tests_properties(asan_canary PROPERTIES
    WILL_FAIL TRUE
    ENVIRONMENT "${GRAPHSTORE_CANARY_ENV}"
  )
endif()

# M-002-S2-yrcj
if("undefined" IN_LIST GRAPHSTORE_SANITIZE)
  add_executable(ubsan_canary ubsan_canary.cpp)
  add_test(NAME ubsan_canary COMMAND ubsan_canary)
  set_tests_properties(ubsan_canary PROPERTIES
    WILL_FAIL TRUE
    ENVIRONMENT "${GRAPHSTORE_CANARY_ENV}"
  )
endif()

# M-002-S9-yrcj: the suite passing under ASAN_OPTIONS=detect_leaks=1 proves
# zero leaks only while LeakSanitizer is live; lsan_canary leaks one block and
# must exit non-zero with a leak report. LeakSanitizer does not run on macOS,
# so the canary is registered only off Apple.
if("address" IN_LIST GRAPHSTORE_SANITIZE AND NOT APPLE)
  add_executable(lsan_canary lsan_canary.cpp)
  add_test(NAME M_002_S9_yrcj_lsan_canary COMMAND lsan_canary)
  set_tests_properties(M_002_S9_yrcj_lsan_canary PROPERTIES
    WILL_FAIL TRUE
    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1:abort_on_error=0"
  )
endif()
