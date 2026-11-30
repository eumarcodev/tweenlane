cmake_minimum_required(VERSION 3.24)

project(tweenlane VERSION 0.1.0 LANGUAGES CXX)

option(TWEENLANE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(TWEENLANE_BUILD_TESTS "Build the unit tests" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT: nothing to install next to the binaries.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Every target links this one to get the same warnings.
add_library(tweenlane_warnings INTERFACE)
if(MSVC)
  target_compile_options(tweenlane_warnings INTERFACE /W4 /permissive- /utf-8)
  if(TWEENLANE_WARNINGS_AS_ERRORS)
    target_compile_options(tweenlane_warnings INTERFACE /WX)
  endif()
endif()
target_compile_definitions(tweenlane_warnings INTERFACE
  WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)

add_library(tweenlane STATIC
  src/core/version.cpp src/core/schedule.cpp src/core/session.cpp)
target_include_directories(tweenlane PUBLIC include)
target_link_libraries(tweenlane PRIVATE tweenlane_warnings dxgi)

add_subdirectory(tools/common)

# Each tool has its own CMakeLists.txt, added by its own pull request.
foreach(tool IN ITEMS tw-guard tw-bench)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/${tool}/CMakeLists.txt")
    add_subdirectory(tools/${tool})
  endif()
endforeach()

enable_testing()
if(TWEENLANE_BUILD_TESTS)
  add_subdirectory(tests)
endif()
