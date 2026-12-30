# graphstore_txn_crash: the transaction program that txn_kill9_loop.sh kills
# and verifies. It is a real program, so the kill -9 proof kills the same
# commit path a user runs. tools/crash is byte-locked, so it lives here. The
# build type and sanitizer list are compiled in for its info mode.
add_executable(graphstore_txn_crash txn_crash.cpp txn_model.cpp txn_model.h)
target_include_directories(graphstore_txn_crash PRIVATE ${PROJECT_SOURCE_DIR}/tools/lookup)
target_link_libraries(graphstore_txn_crash PRIVATE graphstore_db)
# A CMake list would split the definition at each ';'.
string(REPLACE ";" "," graphstore_txn_crash_sanitize "${GRAPHSTORE_SANITIZE}")
target_compile_definitions(graphstore_txn_crash PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_txn_crash_sanitize}"
)
graphstore_target_warnings(graphstore_txn_crash)
