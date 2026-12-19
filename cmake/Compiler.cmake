# This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
#
# GCC or Clang on a Unix, or GCC on Windows (MSYS2's UCRT64): C++23, the warnings, the sanitizers. rooftree-core-interface carries them,
# every target of ours links it

if(NOT UNIX AND NOT MINGW)
  message(FATAL_ERROR "On Windows Rooftree builds with GCC from MSYS2's UCRT64 environment only, see docs/34-layout-and-build.md")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(ROOFTREE_GCC ON)
  set(minimum 14.0)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  set(ROOFTREE_CLANG ON)
  set(minimum 18.0)
else()
  message(FATAL_ERROR "${CMAKE_CXX_COMPILER_ID} isn't supported, use GCC or Clang")
endif()
if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS minimum)
  message(FATAL_ERROR "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}: Rooftree needs ${minimum} or later (C++23: <print>, <expected>, <stacktrace>)")
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

if(WITH_LINKER)
  include(CheckLinkerFlag)
  check_linker_flag(CXX "-fuse-ld=${WITH_LINKER}" linker_works)
  if(linker_works)
    add_link_options("-fuse-ld=${WITH_LINKER}")
  else()
    message(WARNING "Linker ${WITH_LINKER} isn't available, using the system's")
  endif()
endif()

add_library(rooftree-core-interface INTERFACE)

if(WITH_WARNINGS)
  target_compile_options(rooftree-core-interface INTERFACE
    -W -Wall -Wextra -Winit-self -Woverloaded-virtual -Wfatal-errors
    -Wno-unused-parameter
    # Members with default initializers are left out of designated initializers on purpose
    -Wno-missing-field-initializers)
  if(ROOFTREE_GCC)
    # False positives with std::optional
    target_compile_options(rooftree-core-interface INTERFACE -Winvalid-pch -Wno-maybe-uninitialized)
  else()
    target_compile_options(rooftree-core-interface INTERFACE -Wimplicit-fallthrough -Wno-mismatched-tags)
  endif()
endif()

# std::stacktrace (ASSERT and ABORT print one) is in libstdc++'s libstdc++exp, with GCC and with Clang
# on libstdc++
target_link_libraries(rooftree-core-interface INTERFACE stdc++exp)
# Release keeps line tables and function names (-g1, not full debug information): the stack traces
# name files and lines, and so do gdb and perf on the deployed binary. Compressed (libbacktrace reads
# zlib sections): the blog is 19 MB instead of 44 (8 without -g1)
target_compile_options(rooftree-core-interface INTERFACE $<$<CONFIG:Release>:-g1>)
if(NOT WIN32)  # its linker can't
  target_link_options(rooftree-core-interface INTERFACE $<$<CONFIG:Release>:-Wl,--compress-debug-sections=zlib>)
endif()

if(WIN32)
  target_compile_definitions(rooftree-core-interface INTERFACE
    # Windows 10: Asio and the headers ask for a version
    _WIN32_WINNT=0x0A00
    # windows.h, which Asio includes, without its macros for names of ours: min, GetObject, GetMessage
    WIN32_LEAN_AND_MEAN NOMINMAX NOGDI NOUSER)
  # More sections in an object file than its format has by default: the templates'
  target_compile_options(rooftree-core-interface INTERFACE -Wa,-mbig-obj)
endif()

if(WITH_COREDEBUG)
  target_compile_options(rooftree-core-interface INTERFACE -g3)
endif()

if(BUILD_TIME_ANALYSIS AND ROOFTREE_CLANG)
  target_compile_options(rooftree-core-interface INTERFACE -ftime-trace)
endif()

if(HELGRIND)
  target_compile_definitions(rooftree-core-interface INTERFACE HELGRIND)
endif()

# Our targets, through rooftree-core-interface; the system's libraries stay as they are
set(sanitizers "")
if(ASAN)
  # Recoverable: with ASAN_OPTIONS=halt_on_error=0 a run reports every error, not only the first
  list(APPEND sanitizers -fsanitize=address -fsanitize-address-use-after-scope -fsanitize-recover=address)
endif()
if(UBSAN)
  list(APPEND sanitizers -fsanitize=undefined)
endif()
if(TSAN)
  list(APPEND sanitizers -fsanitize=thread)
endif()
if(MSAN)
  if(NOT ROOFTREE_CLANG)
    message(FATAL_ERROR "MSAN needs Clang")
  endif()
  list(APPEND sanitizers -fsanitize=memory -fsanitize-memory-track-origins)
endif()
if(sanitizers)
  target_compile_options(rooftree-core-interface INTERFACE -fno-omit-frame-pointer ${sanitizers})
  target_link_options(rooftree-core-interface INTERFACE -fno-omit-frame-pointer ${sanitizers})
endif()
