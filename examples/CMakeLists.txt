# The C hosts of the examples (docs/internals/repository.md); `make test` also runs them.
foreach(example embed-c embed-game)
  file(GLOB src ${CMAKE_CURRENT_SOURCE_DIR}/${example}/*.c)
  add_executable(${example} ${src})
  tork_set_flags(${example})
  target_link_libraries(${example} PRIVATE tork)
endforeach()

find_package(SDL3 QUIET)

set(COMMON_EDITOR ${CMAKE_CURRENT_SOURCE_DIR}/common/live_editor.c)

file(GLOB engine_src ${CMAKE_CURRENT_SOURCE_DIR}/embed-game-engine/*.c)
add_executable(embed-game-engine ${engine_src} ${COMMON_EDITOR})
tork_set_flags(embed-game-engine)
target_include_directories(embed-game-engine PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_link_libraries(embed-game-engine PRIVATE tork tork_math)

add_executable(embed-gear-swarm
  ${CMAKE_CURRENT_SOURCE_DIR}/embed-gear-swarm/swarm.c
  ${CMAKE_CURRENT_SOURCE_DIR}/embed-gear-swarm/desktop.c
  ${COMMON_EDITOR})
tork_set_flags(embed-gear-swarm)
target_include_directories(embed-gear-swarm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_link_libraries(embed-gear-swarm PRIVATE tork tork_math)

add_executable(embed-obby
  ${CMAKE_CURRENT_SOURCE_DIR}/embed-obby/obby.c
  ${CMAKE_CURRENT_SOURCE_DIR}/embed-obby/desktop.c
  ${COMMON_EDITOR})
tork_set_flags(embed-obby)
target_include_directories(embed-obby PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_link_libraries(embed-obby PRIVATE tork tork_math)

foreach(interactive embed-game-engine embed-gear-swarm embed-obby)
  if(SDL3_FOUND)
    target_link_libraries(${interactive} PRIVATE SDL3::SDL3)
  else()
    target_compile_definitions(${interactive} PRIVATE ENGINE_HEADLESS)
  endif()
endforeach()

add_test(NAME example_embed_c COMMAND embed-c ${CMAKE_CURRENT_SOURCE_DIR}/embed-c/script.tork)
add_test(NAME example_embed_game COMMAND embed-game ${CMAKE_CURRENT_SOURCE_DIR}/embed-game/game.tork)
file(GLOB engine_shapes ${CMAKE_CURRENT_SOURCE_DIR}/embed-game-engine/Sources/Shapes/*.tork)
add_test(NAME example_embed_game_engine COMMAND embed-game-engine --headless ${engine_shapes})
add_test(NAME example_embed_gear_swarm COMMAND embed-gear-swarm --headless ${CMAKE_CURRENT_SOURCE_DIR}/embed-gear-swarm/swarm.tork)
add_test(NAME example_embed_obby COMMAND embed-obby --headless ${CMAKE_CURRENT_SOURCE_DIR}/embed-obby/obby.tork)
