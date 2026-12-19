add_subdirectory(arena)
add_subdirectory(tunnel)
# Reads /proc and uses the terminal as Unix does: deployed on Linux only
if(NOT WIN32)
  add_subdirectory(blog)
endif()
