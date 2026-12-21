# libtork unit tests (tests/AGENTS.md), built from source with AddressSanitizer,
# UBSan and TORK_ASSERT. Run with ctest.
enable_language(CXX)
file(GLOB TORK_TEST_VM_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/libtork/src/vm/*.c)
if(MSVC)
  set(TORK_SAN)
else()
  set(TORK_SAN -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
endif()

foreach(name mem string table gc)
  add_executable(${name}_test ${name}_test.c ${TORK_TEST_VM_SOURCES})
  tork_set_flags(${name}_test)
  target_compile_definitions(${name}_test PRIVATE TORK_ASSERT)
  target_include_directories(${name}_test PRIVATE ${CMAKE_SOURCE_DIR}/libtork/include
    ${CMAKE_SOURCE_DIR}/libtork/src/bytecode ${CMAKE_SOURCE_DIR}/libtork/src/vm)
  target_compile_options(${name}_test PRIVATE ${TORK_SAN})
  target_link_options(${name}_test PRIVATE ${TORK_SAN})
  add_test(NAME libtork_${name} COMMAND ${name}_test)
endforeach()

# docs/internals/compiler.md: the compiler front end, with its case files.
file(GLOB TORK_TEST_COMPILER_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/libtork/src/compiler/*.c)
file(GLOB TORK_TEST_LIB_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/libtork/src/lib/*.c)
get_property(TORK_TEST_CHUNKS GLOBAL PROPERTY TORK_STDLIB_CHUNKS)
set_source_files_properties(${TORK_TEST_CHUNKS} PROPERTIES GENERATED TRUE)
list(APPEND TORK_TEST_LIB_SOURCES ${TORK_TEST_CHUNKS})
foreach(name front vm)
  add_executable(${name}_test ${name}_test.c ${TORK_TEST_VM_SOURCES} ${TORK_TEST_LIB_SOURCES}
    ${TORK_TEST_COMPILER_SOURCES})
  tork_set_flags(${name}_test)
  add_dependencies(${name}_test tork_std_chunks)
  set_target_properties(${name}_test PROPERTIES C_EXTENSIONS ON)
  target_compile_definitions(${name}_test PRIVATE TORK_ASSERT)
  target_include_directories(${name}_test PRIVATE ${CMAKE_SOURCE_DIR}/libtork/include
    ${CMAKE_SOURCE_DIR}/libtork/src/bytecode ${CMAKE_SOURCE_DIR}/libtork/src/vm
    ${CMAKE_SOURCE_DIR}/libtork/src/compiler)
  target_compile_options(${name}_test PRIVATE ${TORK_SAN})
  target_link_options(${name}_test PRIVATE ${TORK_SAN})
  add_test(NAME libtork_${name} COMMAND ${name}_test ${CMAKE_SOURCE_DIR})
endforeach()

target_link_libraries(vm_test PRIVATE tork_math tork_concurrency)

file(GLOB TORK_TEST_TOOLS_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/libtork/src/compiler/tools/*.c)
target_sources(front_test PRIVATE ${TORK_TEST_TOOLS_SOURCES})

# docs/embedding/c-api.md: the headers also compile as C++.
add_library(headers_cpp OBJECT headers.cpp)
set_target_properties(headers_cpp PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(headers_cpp PRIVATE /W4 /wd4324)
else()
  target_compile_options(headers_cpp PRIVATE -Wall -Wextra -pedantic)
endif()
target_include_directories(headers_cpp PRIVATE ${CMAKE_SOURCE_DIR}/libtork/include
  ${CMAKE_SOURCE_DIR}/libtork/src/bytecode ${CMAKE_SOURCE_DIR}/libtork/src/vm)

# docs/embedding/c-api.md: a host using only the public headers, linked with libtork.
add_executable(api_test api_test.c)
tork_set_flags(api_test)
target_link_libraries(api_test PRIVATE tork_math tork_concurrency tork_foundation tork)
if(NOT MSVC AND NOT WIN32)
  target_link_libraries(api_test PRIVATE m)
endif()
target_compile_options(api_test PRIVATE ${TORK_SAN})
target_link_options(api_test PRIVATE ${TORK_SAN})
add_test(NAME libtork_api COMMAND api_test)
