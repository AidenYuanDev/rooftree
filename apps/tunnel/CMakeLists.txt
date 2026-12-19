# Everything but the two main functions: the tests link it as well
add_library(tunnel-core STATIC)

CollectAndAddSourceFiles(tunnel-core ${CMAKE_CURRENT_SOURCE_DIR}/core)

target_link_libraries(tunnel-core
  PRIVATE
    rooftree-core-interface
  PUBLIC
    rooftree-network)

set_target_properties(tunnel-core
  PROPERTIES
    COMPILE_WARNING_AS_ERROR ${WITH_WARNINGS_AS_ERRORS}
    FOLDER "apps")

add_executable(tunnel_server ServerMain.cpp)
add_executable(tunnel_client ClientMain.cpp WindowsService.cpp WindowsService.h)

file(MAKE_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY})
foreach(program tunnel_server tunnel_client)
  target_link_libraries(${program}
    PRIVATE
      rooftree-core-interface
      tunnel-core)
  set_target_properties(${program}
    PROPERTIES
      COMPILE_WARNING_AS_ERROR ${WITH_WARNINGS_AS_ERRORS}
      FOLDER "apps")
  # Not copied to a .yaml: without a token of one's own there is nothing to start
  file(COPY_FILE
    ${CMAKE_CURRENT_SOURCE_DIR}/${program}.yaml.dist
    ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${program}.yaml.dist
    ONLY_IF_DIFFERENT)
endforeach()

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
