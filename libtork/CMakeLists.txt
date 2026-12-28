# libtork: the drop-in core. Builds alone or as part of the repository.
cmake_minimum_required(VERSION 3.16)
project(libtork VERSION 0.3.0 LANGUAGES C)

option(TORK_WERROR "Treat compiler warnings as errors" OFF)
set(TORK_PROFILE_HEADER "" CACHE FILEPATH "Optional build-profile header (tork build --profile)")

if(NOT COMMAND tork_set_flags)
  # Compiler flags required by docs/internals/repository.md. Shared with batteries and toolchain.
  function(tork_set_flags target)
    set_target_properties(${target} PROPERTIES
      C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    if(TORK_PROFILE_HEADER)
      target_compile_definitions(${target} PRIVATE "TORK_PROFILE_HEADER=\"${TORK_PROFILE_HEADER}\"")
    endif()
    if(MSVC)
      target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
      target_compile_options(${target} PRIVATE /W4 /wd4127 /wd4204 /wd4221 /wd4324 /wd4456 /wd4457 /wd4459 /wd4702 /wd4706
        $<$<BOOL:${TORK_WERROR}>:/WX>)
    else()
      target_compile_options(${target} PRIVATE -Wall -Wextra -pedantic
        $<$<BOOL:${TORK_WERROR}>:-Werror>)
    endif()
  endfunction()
endif()

# Public headers: the only include path other layers may use (docs/internals/repository.md).
add_library(tork_public INTERFACE)
target_include_directories(tork_public INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/include)
add_library(tork::public ALIAS tork_public)

file(GLOB TORK_VM_SOURCES CONFIGURE_DEPENDS src/vm/*.c)
file(GLOB TORK_LIB_SOURCES CONFIGURE_DEPENDS src/lib/*.c)
file(GLOB TORK_COMPILER_SOURCES CONFIGURE_DEPENDS src/compiler/*.c)

# Native VM/compiler only: the generator never links its own generated library.
set(TORK_NATIVE_EMBED "" CACHE FILEPATH "Native Tork bytecode embedder for cross builds")
if(TORK_NATIVE_EMBED)
  add_executable(tork_std_embed IMPORTED GLOBAL)
  set_target_properties(tork_std_embed PROPERTIES IMPORTED_LOCATION "${TORK_NATIVE_EMBED}")
elseif(CMAKE_CROSSCOMPILING)
  message(FATAL_ERROR "Cross builds require -DTORK_NATIVE_EMBED=<native embedder>")
else()
  foreach(part VM COMPILER)
    string(TOLOWER ${part} name)
    add_library(tork_bootstrap_${name} OBJECT ${TORK_${part}_SOURCES})
    tork_set_flags(tork_bootstrap_${name})
    target_include_directories(tork_bootstrap_${name} PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src/bytecode)
    if(part STREQUAL "VM")
      target_include_directories(tork_bootstrap_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/vm)
    endif()
    if(MSVC)
      target_compile_options(tork_bootstrap_${name} PRIVATE /UTORK_NO_COMPILER)
    else()
      target_compile_options(tork_bootstrap_${name} PRIVATE -UTORK_NO_COMPILER)
    endif()
  endforeach()
  add_executable(tork_std_embed tools/embed.c $<TARGET_OBJECTS:tork_bootstrap_vm>
    $<TARGET_OBJECTS:tork_bootstrap_compiler>)
  tork_set_flags(tork_std_embed)
  target_include_directories(tork_std_embed PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  if(NOT MSVC)
    target_link_libraries(tork_std_embed PRIVATE m)
  endif()
endif()

set(table_source ${CMAKE_CURRENT_SOURCE_DIR}/src/lib/table/algorithms.tork)
set(table_chunk ${CMAKE_CURRENT_BINARY_DIR}/stdlib_table.c)
add_custom_command(OUTPUT ${table_chunk}
  COMMAND tork_std_embed ${table_chunk} stdlib_table Table ${table_source}
  DEPENDS tork_std_embed ${table_source})
set(TORK_STDLIB_CHUNKS ${table_chunk})
set_property(GLOBAL PROPERTY TORK_STDLIB_CHUNKS "${TORK_STDLIB_CHUNKS}")
add_custom_target(tork_std_chunks DEPENDS ${TORK_STDLIB_CHUNKS})
list(APPEND TORK_LIB_SOURCES ${TORK_STDLIB_CHUNKS})

# Each part gets only the include paths it is allowed (docs/internals/repository.md):
#   vm       include/, src/bytecode and src/vm
#   lib      include/, src/bytecode and src/vm
#   compiler include/ and src/bytecode (docs/internals/repository.md)
set(TORK_PARTS)
foreach(part VM LIB COMPILER)
  if(TORK_${part}_SOURCES)
    string(TOLOWER ${part} name)
    add_library(tork_${name} OBJECT ${TORK_${part}_SOURCES})
    tork_set_flags(tork_${name})
    target_include_directories(tork_${name} PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src/bytecode)
    if(NOT part STREQUAL "COMPILER")
      target_include_directories(tork_${name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/vm)
    endif()
    list(APPEND TORK_PARTS $<TARGET_OBJECTS:tork_${name}>)
  endif()
endforeach()

if(TORK_PARTS)
  add_library(tork STATIC ${TORK_PARTS})
  target_link_libraries(tork PUBLIC tork_public)
  if(NOT MSVC AND NOT WIN32)
    target_link_libraries(tork PUBLIC m)
  endif()
  add_library(tork::tork ALIAS tork)
endif()
