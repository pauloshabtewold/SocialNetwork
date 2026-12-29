# graphstore_server_core: the server, client and loadgen programs over
# DurableNetwork, standard library and POSIX sockets only.
add_library(graphstore_server_core STATIC protocol.cpp protocol.h server.cpp server.h client.cpp client.h)
target_include_directories(graphstore_server_core PUBLIC ${PROJECT_SOURCE_DIR}/tools/server)
target_link_libraries(graphstore_server_core PUBLIC graphstore_cli_core)
graphstore_target_warnings(graphstore_server_core)
