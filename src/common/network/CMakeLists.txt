add_library(rooftree-network)

set(excluded ${CMAKE_CURRENT_SOURCE_DIR}/PrecompiledHeaders)
if(NOT REALITY)
  list(APPEND excluded ${CMAKE_CURRENT_SOURCE_DIR}/reality)
endif()

CollectAndAddSourceFiles(
  rooftree-network
  ${CMAKE_CURRENT_SOURCE_DIR}
  EXCLUDE
    ${excluded})

target_link_libraries(rooftree-network
  PRIVATE
    rooftree-core-interface
    utf8cpp
    boost-url
    kcp
  PUBLIC
    rooftree-common)

if(REALITY)
  target_link_libraries(rooftree-network PRIVATE reality)
endif()

set_target_properties(rooftree-network
  PROPERTIES
    COMPILE_WARNING_AS_ERROR ${WITH_WARNINGS_AS_ERRORS}
    FOLDER "rooftree")

if(USE_COREPCH)
  target_precompile_headers(rooftree-network PRIVATE PrecompiledHeaders/networkPCH.h)
endif()
