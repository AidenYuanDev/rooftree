# The tunnel's own tests, ctest runs them with the framework's
include("${Catch2_DIR}/Catch.cmake")

add_executable(tunnel-tests)

CollectAndAddSourceFiles(tunnel-tests ${CMAKE_CURRENT_SOURCE_DIR} HEADER_VISIBILITY PRIVATE)

# NetworkTestHelpers.h and TestCertificate.h
target_include_directories(tunnel-tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)

target_link_libraries(tunnel-tests
  PRIVATE
    rooftree-core-interface
    tunnel-core
    catch2)

set_target_properties(tunnel-tests
  PROPERTIES
    COMPILE_WARNING_AS_ERROR ${WITH_WARNINGS_AS_ERRORS}
    FOLDER "tests")

catch_discover_tests(tunnel-tests)
