# Tork: builds every layer. Each layer also builds alone from its own folder.
cmake_minimum_required(VERSION 3.16)
project(tork VERSION 0.2.0 LANGUAGES C)
enable_testing()

# Generated files live only under build/ (AGENTS.md): cmake -S . -B build/cmake
if(NOT CMAKE_BINARY_DIR MATCHES "^${CMAKE_SOURCE_DIR}/build(/|$)")
  message(FATAL_ERROR "Use a build folder under build/, e.g. cmake -S . -B build/cmake")
endif()

option(TORK_BUILD_TESTS "Build libtork unit tests" ON)
option(TORK_BUILD_EXAMPLES "Build C host examples" ON)

add_subdirectory(libtork)
add_subdirectory(batteries)
add_subdirectory(toolchain)
if(TORK_BUILD_TESTS)
  add_subdirectory(tests/libtork)
endif()
if(TARGET tork AND TORK_BUILD_EXAMPLES)
  add_subdirectory(examples)
endif()
