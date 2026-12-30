# graphstore_db adapts the graph model to the page store through Network's
# public API, so src/graph needs no storage include. It links only the C++
# standard library, graphstore_graph and graphstore_storage.
add_library(graphstore_db STATIC
  durable_network.cpp
  durable_network.h
  transaction.cpp
  transaction.h
  network_store.cpp
  network_store.h
  row_convert.cpp
  row_convert.h
)
# Headers are included as "db/<file>.h" and "graph/<file>.h".
target_include_directories(graphstore_db PUBLIC ${PROJECT_SOURCE_DIR}/src)
# graphstore_storage is PUBLIC because durable_network.h exposes storage
# types (Status, Result, DurableOptions, RecoveryReport) to its callers.
target_link_libraries(graphstore_db
  PUBLIC graphstore_graph graphstore_storage
)
graphstore_target_warnings(graphstore_db)
