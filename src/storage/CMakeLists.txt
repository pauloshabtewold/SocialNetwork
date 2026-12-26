# The page store links only the operating system's thread library: it uses
# only the C++ standard library and the POSIX calls of the operating system
# (open, pread, pwrite, fsync, fcntl). std::thread, std::mutex and
# std::condition_variable need that library on older glibc.
# Sources are globbed so a later storage layer adds its files without editing
# this list.
file(GLOB GRAPHSTORE_STORAGE_SOURCES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/*.h
)

add_library(graphstore_storage STATIC ${GRAPHSTORE_STORAGE_SOURCES})
# Headers are included as "storage/<file>.h", so the exported directory is src.
target_include_directories(graphstore_storage PUBLIC ${PROJECT_SOURCE_DIR}/src)
find_package(Threads REQUIRED)
# PUBLIC so graphstore_db, the tests and the tools link it too.
target_link_libraries(graphstore_storage PUBLIC Threads::Threads)
graphstore_target_warnings(graphstore_storage)
