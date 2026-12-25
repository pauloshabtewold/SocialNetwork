# The page store links nothing: it uses only the C++ standard library and the
# POSIX calls of the operating system (open, pread, pwrite, fsync, fcntl).
# Sources are globbed so a later storage layer adds its files without editing
# this list.
file(GLOB GRAPHSTORE_STORAGE_SOURCES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/*.h
)

add_library(graphstore_storage STATIC ${GRAPHSTORE_STORAGE_SOURCES})
# Headers are included as "storage/<file>.h", so the exported directory is src.
target_include_directories(graphstore_storage PUBLIC ${PROJECT_SOURCE_DIR}/src)
graphstore_target_warnings(graphstore_storage)
