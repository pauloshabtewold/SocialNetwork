# The graph model links nothing beyond the C++ standard library: GoogleTest is
# linked only into tests/ so the engine stays stdlib-only.
add_library(graphstore_graph STATIC
  incomingPost.cpp
  incomingPost.h
  network.cpp
  network.h
  post.cpp
  post.h
  user.cpp
  user.h
)
target_include_directories(graphstore_graph PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
graphstore_target_warnings(graphstore_graph)
