# batteries: optional libraries. Builds alone or as part of the repository.
cmake_minimum_required(VERSION 3.16)
project(tork_batteries C)

if(NOT TARGET tork_public)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../libtork
    ${CMAKE_CURRENT_BINARY_DIR}/libtork)
endif()

set(TORK_BATTERIES foundation math concurrency testing logging inspect io system networking)
set(TORK_MODULE_foundation Foundation)
set(TORK_MODULE_testing Testing)
set(TORK_MODULE_io IO)
set(TORK_MODULE_system System)
set(TORK_MODULE_math Math)
set(TORK_MODULE_concurrency Concurrency)
set(TORK_MODULE_logging Logging)
set(TORK_MODULE_inspect Inspect)
set(TORK_MODULE_networking Networking)

# The core-owned native bootstrap also embeds optional batteries.

# Each battery: native/*.c compiled with libtork's public headers and its own
# include/ only (docs/batteries/README.md, docs/internals/repository.md), plus src/*.tork then <name>.tork as
# embedded bytecode.
foreach(battery ${TORK_BATTERIES})
  file(GLOB sources CONFIGURE_DEPENDS ${battery}/native/*.c)
  if(sources)
    file(GLOB tork_sources CONFIGURE_DEPENDS ${battery}/src/*.tork)
    list(SORT tork_sources)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${battery}/${battery}.tork)
      list(APPEND tork_sources ${CMAKE_CURRENT_SOURCE_DIR}/${battery}/${battery}.tork)
    endif()
    set(embedded)
    if(tork_sources)
      set(embedded ${CMAKE_CURRENT_BINARY_DIR}/${battery}/embedded.c)
      add_custom_command(OUTPUT ${embedded}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/${battery}
        COMMAND tork_std_embed ${embedded} ${battery} ${TORK_MODULE_${battery}} ${tork_sources}
        DEPENDS tork_std_embed ${tork_sources}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
      set_property(GLOBAL APPEND PROPERTY TORK_BATTERY_CHUNKS ${embedded})
    endif()
    add_library(tork_${battery} STATIC ${sources} ${embedded})
    tork_set_flags(tork_${battery})
    target_include_directories(tork_${battery} PUBLIC
      ${CMAKE_CURRENT_SOURCE_DIR}/${battery}/include)
    target_link_libraries(tork_${battery} PUBLIC tork_public)
  endif()
endforeach()
if(TARGET tork_io AND NOT EMSCRIPTEN AND NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(tork_io PUBLIC Threads::Threads)
endif()
if(TARGET tork_system AND TARGET tork_io)
  target_link_libraries(tork_system PUBLIC tork_io)
endif()
