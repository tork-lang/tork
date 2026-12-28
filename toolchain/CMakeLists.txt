# toolchain: the tork command. Builds alone or as part of the repository.
cmake_minimum_required(VERSION 3.16)
project(tork_toolchain C)

if(NOT TARGET tork_public)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../batteries
    ${CMAKE_CURRENT_BINARY_DIR}/batteries)
endif()

# One executable from every tool folder (docs/toolchain/README.md).
set(TORK_TOOLS cli repl build check fmt lint doc debug lsp package aot aot/backends/tork2c target)
set(sources)
foreach(tool ${TORK_TOOLS})
  file(GLOB tool_sources CONFIGURE_DEPENDS ${tool}/*.c)
  list(APPEND sources ${tool_sources})
endforeach()
if(WIN32)
  list(FILTER sources EXCLUDE REGEX "(^|/)(posix|term_posix|reader_posix)\\.c$")
else()
  list(FILTER sources EXCLUDE REGEX "(^|/)(win32|term_win32|reader_win32)\\.c$")
endif()

# The developer tools' front end (docs/toolchain/README.md) lives beside the
# compiler but is built into this command only.
set(TKT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../libtork/src/compiler/tools)
file(GLOB tkt_sources CONFIGURE_DEPENDS ${TKT_DIR}/*.c)
list(APPEND sources ${tkt_sources})

# The checker's definition files and the batteries' Tork sources,
# embedded (docs/toolchain/check.md), as the Makefile does.
set(TORK_NATIVE_EMBEDDEFS "" CACHE FILEPATH "Native tork_embeddefs generator for cross builds")
if(TORK_NATIVE_EMBEDDEFS)
  add_executable(tork_embeddefs IMPORTED GLOBAL)
  set_target_properties(tork_embeddefs PROPERTIES IMPORTED_LOCATION "${TORK_NATIVE_EMBEDDEFS}")
elseif(CMAKE_CROSSCOMPILING)
  message(FATAL_ERROR "Cross builds require -DTORK_NATIVE_EMBEDDEFS=<native embeddefs>")
else()
  add_executable(tork_embeddefs check/gen/embeddefs.c)
  tork_set_flags(tork_embeddefs)
endif()
set(defs_args ${CMAKE_CURRENT_SOURCE_DIR}/check/types.tork)
set(defs_deps ${CMAKE_CURRENT_SOURCE_DIR}/check/types.tork)
set(BDIR ${CMAKE_CURRENT_SOURCE_DIR}/../batteries)
foreach(pair foundation:Foundation math:Math concurrency:Concurrency testing:Testing logging:Logging inspect:Inspect system:System io:IO)
  string(REPLACE ":" ";" parts ${pair})
  list(GET parts 0 b)
  list(GET parts 1 mod)
  file(GLOB native ${BDIR}/${b}/native/*.c)
  if(native)
    file(GLOB bsrc CONFIGURE_DEPENDS ${BDIR}/${b}/src/*.tork)
    list(SORT bsrc)
    if(EXISTS ${BDIR}/${b}/types.tork)
      set(btypes ${BDIR}/${b}/types.tork)
      list(APPEND defs_deps ${btypes})
    else()
      set(btypes -)
    endif()
    list(APPEND defs_args -- ${mod} ${btypes} ${bsrc} ${BDIR}/${b}/${b}.tork)
    list(APPEND defs_deps ${bsrc} ${BDIR}/${b}/${b}.tork)
  endif()
endforeach()
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/defs.c
  COMMAND tork_embeddefs ${CMAKE_CURRENT_BINARY_DIR}/defs.c ${defs_args}
  DEPENDS tork_embeddefs ${defs_deps})
list(APPEND sources ${CMAKE_CURRENT_BINARY_DIR}/defs.c)

# The C sources AOT builds need, embedded (docs/toolchain/aot.md, "Where the
# runtime comes from"), as the Makefile does; none on Windows, which has no AOT.
get_filename_component(REPO ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
set(aot_src)
set(aot_gen)
set(aot_deps)
if(NOT WIN32)
  file(GLOB aot_src RELATIVE ${REPO} CONFIGURE_DEPENDS
    ${REPO}/libtork/include/*.h
    ${REPO}/libtork/src/vm/*.[ch] ${REPO}/libtork/src/lib/*.[ch]
    ${REPO}/libtork/src/compiler/*.[ch] ${REPO}/libtork/src/bytecode/*.[ch]
    ${REPO}/libtork/src/compiler/tools/*.def
    ${REPO}/toolchain/aot/runtime/*.[ch] ${REPO}/hosts/torkhost/*/*.[ch]
    ${REPO}/batteries/*/include/*.h ${REPO}/batteries/*/native/*.[ch])
  foreach(f ${aot_src})
    list(APPEND aot_deps ${REPO}/${f})
  endforeach()
  get_property(chunks GLOBAL PROPERTY TORK_STDLIB_CHUNKS)
  list(APPEND aot_gen build/make/libtork/stdlib_table.c=${chunks})
  list(APPEND aot_deps ${chunks})
  get_property(embedded GLOBAL PROPERTY TORK_BATTERY_CHUNKS)
  foreach(chunk ${embedded})
    get_filename_component(dir ${chunk} DIRECTORY)
    get_filename_component(b ${dir} NAME)
    list(APPEND aot_gen build/make/batteries/${b}/embedded.c=${chunk})
    list(APPEND aot_deps ${chunk})
  endforeach()
endif()
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/srcfiles.c
  COMMAND tork_embeddefs --files ${CMAKE_CURRENT_BINARY_DIR}/srcfiles.c ${REPO} ${aot_src} ${aot_gen}
  DEPENDS tork_embeddefs ${aot_deps})
list(APPEND sources ${CMAKE_CURRENT_BINARY_DIR}/srcfiles.c)

if(sources)
  add_executable(tork_cli ${sources})
  target_include_directories(tork_cli PRIVATE ${TKT_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/target)
  set_target_properties(tork_cli PROPERTIES OUTPUT_NAME tork)
  tork_set_flags(tork_cli)
  target_link_libraries(tork_cli PRIVATE tork_public)
  # The debugger's DAP reader thread (debug/reader_posix.c on POSIX; kernel32 on Win32).
  if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(tork_cli PRIVATE Threads::Threads)
  endif()
  foreach(battery foundation math concurrency testing logging inspect system io networking)
    if(TARGET tork_${battery})
      target_link_libraries(tork_cli PRIVATE tork_${battery})
    endif()
  endforeach()
  if(TARGET tork)
    target_link_libraries(tork_cli PRIVATE tork)
  endif()
endif()

add_library(tork_aot STATIC aot/runtime/tork_aot_rt.c)
target_include_directories(tork_aot
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/aot/runtime
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../libtork/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../libtork/src/vm
    ${CMAKE_CURRENT_SOURCE_DIR}/../libtork/src/bytecode)
tork_set_flags(tork_aot)

add_library(torkhost STATIC ${CMAKE_CURRENT_SOURCE_DIR}/../hosts/torkhost/src/tork_host.c)
target_include_directories(torkhost
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../hosts/torkhost/include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../libtork/include)
tork_set_flags(torkhost)
