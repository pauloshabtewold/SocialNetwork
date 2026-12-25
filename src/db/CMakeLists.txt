# graphstore_db adapts the graph model to the page store; it links only the
# standard library, graphstore_graph and graphstore_storage.
add_library(graphstore_db STATIC
  network_store.cpp
  network_store.h
)
target_include_directories(graphstore_db PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(graphstore_db
  PUBLIC graphstore_graph
  PRIVATE graphstore_storage
)
graphstore_target_warnings(graphstore_db)
