# Warning set shared by the engine and test targets. Applied per target, not
# globally, so third-party code fetched for tests (GoogleTest) is not held to it.
function(graphstore_target_warnings target)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  if(GRAPHSTORE_WERROR)
    target_compile_options(${target} PRIVATE -Werror)
  endif()
endfunction()
