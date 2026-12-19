# REALITY for RealityStream.h: go/ built into a static library with a C interface, its Go runtime
# included. The Go modules it needs (go.mod, pinned by go.sum) are downloaded by the first build and
# cached by Go, nothing else of Rooftree's build downloads anything
if(WIN32)
  message(FATAL_ERROR "REALITY isn't there on Windows: it hands file descriptors and a socketpair to Go")
endif()
find_program(GO_EXECUTABLE go)
if(NOT GO_EXECUTABLE)
  message(FATAL_ERROR "REALITY needs Go 1.27 or later")
endif()
# The system's go itself, not one a go.mod elsewhere asks for
execute_process(
  COMMAND ${CMAKE_COMMAND} -E env GOTOOLCHAIN=local ${GO_EXECUTABLE} env GOVERSION
  OUTPUT_VARIABLE go_version OUTPUT_STRIP_TRAILING_WHITESPACE)
string(REGEX MATCH "[0-9]+\\.[0-9.]+" go_version "${go_version}")
if(go_version VERSION_LESS 1.27)
  message(FATAL_ERROR "REALITY needs Go 1.27 or later, ${GO_EXECUTABLE} is ${go_version}")
endif()

set(archive ${CMAKE_CURRENT_BINARY_DIR}/libreality.a)
set(header ${CMAKE_CURRENT_BINARY_DIR}/libreality.h)
file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/go/*.go)
list(FILTER sources EXCLUDE REGEX "_test\\.go$")

add_custom_command(
  OUTPUT ${archive} ${header}
  COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=1 CC=${CMAKE_C_COMPILER} GOTOOLCHAIN=local
          ${GO_EXECUTABLE} build -trimpath -ldflags "-s -w" -buildmode=c-archive -o ${archive} .
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/go
  DEPENDS ${sources} ${CMAKE_CURRENT_SOURCE_DIR}/go/go.mod ${CMAKE_CURRENT_SOURCE_DIR}/go/go.sum
  COMMENT "Building libreality.a with Go"
  VERBATIM)
add_custom_target(reality-archive DEPENDS ${archive} ${header})

add_library(reality INTERFACE)
add_dependencies(reality reality-archive)

target_include_directories(reality SYSTEM
  INTERFACE
    ${CMAKE_CURRENT_BINARY_DIR})

# resolv: Go's resolver asks the system's
target_link_libraries(reality
  INTERFACE
    ${archive}
    threads
    resolv)
