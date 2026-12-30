# graphstore: the command-line tool and interactive shell over DurableNetwork.
# The commands live in graphstore_cli_core so tests/cli_tools can run them in
# process; main.cpp only parses argv and opens the store.
add_library(graphstore_cli_core STATIC commands.cpp commands.h txn_shell.cpp txn_shell.h)
target_include_directories(graphstore_cli_core
  PUBLIC ${PROJECT_SOURCE_DIR}/tools/cli
  PRIVATE ${PROJECT_SOURCE_DIR}/tools/lookup ${PROJECT_SOURCE_DIR}/tools/bench
)
target_link_libraries(graphstore_cli_core PUBLIC graphstore_db)
# bench_data.h's inline printInfo reads these, so every target including it
# defines them. A CMake list would split the definition at each ';'.
string(REPLACE ";" "," graphstore_cli_sanitize "${GRAPHSTORE_SANITIZE}")
target_compile_definitions(graphstore_cli_core PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_cli_sanitize}"
)
graphstore_target_warnings(graphstore_cli_core)

add_executable(graphstore main.cpp)
target_include_directories(graphstore PRIVATE ${PROJECT_SOURCE_DIR}/tools/lookup)
target_link_libraries(graphstore PRIVATE graphstore_cli_core)
target_compile_definitions(graphstore PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_cli_sanitize}"
)
graphstore_target_warnings(graphstore)
