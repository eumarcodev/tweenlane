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

# The shaders are compiled with dxc from the Windows SDK at build time; nothing is compiled at run
# time and no DXIL is kept in Git.
file(GLOB sdk_bins "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/10.*/x64")
list(SORT sdk_bins COMPARE NATURAL ORDER DESCENDING)
find_program(TWEENLANE_DXC NAMES dxc HINTS ${sdk_bins})
if(NOT TWEENLANE_DXC)
  message(FATAL_ERROR
    "dxc.exe was not found. It comes with the Windows 10/11 SDK (bin/<version>/x64). "
    "Install the SDK, or pass -DTWEENLANE_DXC=<path to dxc.exe>.")
endif()
set(shader_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
set(blend_header "${shader_dir}/blend_cs.h")
add_custom_command(
  OUTPUT "${blend_header}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${shader_dir}"
  COMMAND "${TWEENLANE_DXC}" -nologo -T cs_6_0 -E main -O3 -WX -Vn tw_blend_cs
          -Fh "${blend_header}" "${CMAKE_CURRENT_SOURCE_DIR}/src/engines/shaders/blend.hlsl"
  DEPENDS src/engines/shaders/blend.hlsl
  COMMENT "dxc blend.hlsl"
  VERBATIM)

add_library(tweenlane STATIC
  src/core/version.cpp src/core/schedule.cpp src/core/session.cpp
  src/engines/factory.cpp src/engines/hold.cpp src/engines/blend.cpp
  src/engines/amf.cpp src/engines/frc.cpp src/engines/frc_trace.cpp "${blend_header}")
target_include_directories(tweenlane PUBLIC include)
target_include_directories(tweenlane PRIVATE src "${shader_dir}")
# Third-party headers: system ones, so their warnings are not ours. They use ole32 (AMFVariant). The
# AMF runtime itself is never linked.
target_include_directories(tweenlane SYSTEM PRIVATE third_party/amf/amf/public/include)
target_link_libraries(tweenlane PRIVATE tweenlane_warnings dxgi d3d12 ole32)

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
