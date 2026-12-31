# graphstore_server_core: the GSP1 protocol, the server and the client behind
# graphstore_server, graphstore_client and graphstore_loadgen. It serves a
# DurableNetwork through graphstore_cli_core and uses only the C++ standard
# library and POSIX sockets, plus the system TLS library in the opt-in TLS
# build; the socket headers are allowed under tools/server only, so the engine
# under src/ never gains them.
add_library(graphstore_server_core STATIC
  protocol.cpp protocol.h
  server.cpp server.h
  client.cpp client.h
  replication.cpp replication.h
  auth.cpp auth.h
  stream.cpp stream.h
  tls_stream.h
)
target_include_directories(graphstore_server_core PUBLIC ${PROJECT_SOURCE_DIR}/tools/server)
target_link_libraries(graphstore_server_core PUBLIC graphstore_cli_core)
# TLS is compiled in only with -DGRAPHSTORE_TLS=ON; the default build gets the
# stub that refuses every TLS call, so it links nothing beyond the C++
# standard library and the OS.
if(GRAPHSTORE_TLS)
  target_sources(graphstore_server_core PRIVATE tls/tls_stream.cpp)
  target_link_libraries(graphstore_server_core PRIVATE OpenSSL::SSL OpenSSL::Crypto)
else()
  target_sources(graphstore_server_core PRIVATE tls_stub.cpp)
endif()
graphstore_target_warnings(graphstore_server_core)

# graphstore_server and graphstore_client: the programs over
# graphstore_server_core. bench_data.h's inline printInfo reads the two build
# definitions; a CMake list would split the definition at each ';'.
string(REPLACE ";" "," graphstore_server_sanitize "${GRAPHSTORE_SANITIZE}")
add_executable(graphstore_server server_main.cpp)
add_executable(graphstore_client client_main.cpp)
foreach(program graphstore_server graphstore_client)
  target_include_directories(${program} PRIVATE ${PROJECT_SOURCE_DIR}/tools/lookup)
  target_link_libraries(${program} PRIVATE graphstore_server_core)
  target_compile_definitions(${program} PRIVATE
    GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    GRAPHSTORE_SANITIZE_LIST="${graphstore_server_sanitize}"
  )
  graphstore_target_warnings(${program})
endforeach()

# graphstore_loadgen: the load generator over graphstore_server_core, with
# the bench headers of tools/lookup and tools/bench.
add_executable(graphstore_loadgen loadgen_main.cpp)
target_include_directories(graphstore_loadgen PRIVATE
  ${PROJECT_SOURCE_DIR}/tools/lookup
  ${PROJECT_SOURCE_DIR}/tools/bench)
target_link_libraries(graphstore_loadgen PRIVATE graphstore_server_core)
target_compile_definitions(graphstore_loadgen PRIVATE
  GRAPHSTORE_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  GRAPHSTORE_SANITIZE_LIST="${graphstore_server_sanitize}"
)
graphstore_target_warnings(graphstore_loadgen)
