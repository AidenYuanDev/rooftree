# Not "4": its package says that 5 isn't compatible, what we use of it is the same
find_package(utf8cpp REQUIRED)
if(utf8cpp_VERSION VERSION_LESS 4)
  message(FATAL_ERROR "utf8cpp 4 or later is needed, this is ${utf8cpp_VERSION}")
endif()

add_library(utf8cpp INTERFACE)

target_link_libraries(utf8cpp
  INTERFACE
    utf8cpp::utf8cpp)
