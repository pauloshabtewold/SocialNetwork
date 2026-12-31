# CMake is the only build. Engine code lives under src/, which admits only
# standard-library, OS and project headers; test code lives under tests/.
cmake_minimum_required(VERSION 3.24)
project(GraphStore LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# OFF by default so local Apple clang builds stay usable; the CI release job
# turns it ON where the gcc toolchain is fixed.
option(GRAPHSTORE_WERROR "Treat compiler warnings as errors" OFF)

# OFF by default so the default build, CI and the engine need no library
# beyond the C++ standard library and the OS; tools/baseline/README.md names
# what the opt-in target links.
option(GRAPHSTORE_BASELINES "Build the opt-in baseline bench" OFF)

# OFF by default so the default build, CI and the engine need no library
# beyond the C++ standard library and the OS; tools/server/README.md names
# what the opt-in TLS build of graphstore_server and graphstore_client links.
option(GRAPHSTORE_TLS "Build TLS into graphstore_server and graphstore_client" OFF)
if(GRAPHSTORE_TLS)
  find_package(OpenSSL 3.0 REQUIRED)
endif()

include(cmake/GraphStoreBuild.cmake)

enable_testing()

add_subdirectory(src/storage)
add_subdirectory(src/graph)
add_subdirectory(src/db)
add_subdirectory(tools/crash)
add_subdirectory(tools/lookup)
add_subdirectory(tools/cli)
add_subdirectory(tools/bench)
add_subdirectory(tools/server)
add_subdirectory(tools/txn_crash)
if(GRAPHSTORE_BASELINES)
  add_subdirectory(tools/baseline)
endif()
add_subdirectory(tests)
# Test directories added outside the locked tests/CMakeLists.txt register
# here.
add_subdirectory(tests/index_tools)
add_subdirectory(tests/docs_index)
add_subdirectory(tests/threads)
add_subdirectory(tests/tsan)
add_subdirectory(tests/concurrency_tools)
add_subdirectory(tests/docs_concurrency)
add_subdirectory(tests/cli_tools)
add_subdirectory(tests/bench_tools)
add_subdirectory(tests/docs_measure)
add_subdirectory(tests/docs_final)
add_subdirectory(tests/docs_readme)
add_subdirectory(tests/bench_m7)
add_subdirectory(tests/baseline)
add_subdirectory(tests/docs_m7)
add_subdirectory(tests/server_tools)
add_subdirectory(tests/m9_hardening)
add_subdirectory(tests/docs_m9_m12)
add_subdirectory(tests/m10_txn)
add_subdirectory(tests/m9_followup)
add_subdirectory(tests/m10_followup)
add_subdirectory(tests/m11_repl)
add_subdirectory(tests/m11_followup)
# Holds the TLS library guard in every configure and the TLS tests when
# GRAPHSTORE_TLS is ON.
add_subdirectory(tests/m12_auth)
add_subdirectory(tests/m12_followup)
