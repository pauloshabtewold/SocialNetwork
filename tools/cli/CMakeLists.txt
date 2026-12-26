# graphstore_cli_core holds the commands; graphstore is the command-line tool
# over DurableNetwork.
string(REPLACE ";" "," graphstore_cli_sanitize "${GRAPHSTORE_SANITIZE}")

add_library(graphstore_cli_core STATIC commands.cpp commands.h)
target_link_libraries(graphstore_cli_core PUBLIC graphstore_db)
target_include_directories(graphstore_cli_core
  PUBLIC ${PROJECT_SOURCE_DIR}/tools/cli
  PRIVATE ${PROJECT_SOURCE_DIR}/tools/lookup
)
target_compile_definitions(graphstore_cli_core PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_cli_sanitize}"
)
graphstore_target_warnings(graphstore_cli_core)

add_executable(graphstore main.cpp)
target_link_libraries(graphstore PRIVATE graphstore_cli_core)
target_include_directories(graphstore PRIVATE ${PROJECT_SOURCE_DIR}/tools/lookup)
target_compile_definitions(graphstore PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_cli_sanitize}"
)
graphstore_target_warnings(graphstore)
