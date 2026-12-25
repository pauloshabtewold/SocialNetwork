# The storage engine uses only the C++ standard library and POSIX; it links
# nothing.
file(GLOB GRAPHSTORE_STORAGE_SOURCES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/*.h
)

add_library(graphstore_storage STATIC ${GRAPHSTORE_STORAGE_SOURCES})
target_include_directories(graphstore_storage PUBLIC ${PROJECT_SOURCE_DIR}/src)
graphstore_target_warnings(graphstore_storage)
