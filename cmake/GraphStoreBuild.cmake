# Warning set shared by the engine and test targets. Applied per target, not
# globally, so third-party code fetched for tests (GoogleTest) is not held to it.
function(graphstore_target_warnings target)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  if(GRAPHSTORE_WERROR)
    target_compile_options(${target} PRIVATE -Werror)
  endif()
endfunction()

set(GRAPHSTORE_SANITIZE "" CACHE STRING
  "Sanitizers for every target, as a CMake list such as address;undefined")

# address,undefined (the -fsanitize spelling) is accepted too. Normalised once
# here so the -fsanitize flags below and the IN_LIST canary registration in
# tests/sanitizer read the same list.
string(REPLACE "," ";" GRAPHSTORE_SANITIZE "${GRAPHSTORE_SANITIZE}")

# Applied as global options rather than per target so GoogleTest is built with
# the same instrumentation: an uninstrumented gtest_main can hide reports that
# cross the library boundary.
if(GRAPHSTORE_SANITIZE)
  list(JOIN GRAPHSTORE_SANITIZE "," graphstore_sanitize_list)
  set(graphstore_sanitize_flags
    -fsanitize=${graphstore_sanitize_list}
    -fno-sanitize-recover=all
    -fno-omit-frame-pointer)
  add_compile_options(${graphstore_sanitize_flags})
  add_link_options(${graphstore_sanitize_flags})
endif()
