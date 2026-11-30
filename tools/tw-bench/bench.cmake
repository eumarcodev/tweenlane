# The benchmark: timing and quality runners (tw-bench).

# The commit the program was built from goes into every result, so it is read at every build.
find_program(TWEENLANE_GIT git)
set(bench_generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
add_custom_target(tw_git_commit
  BYPRODUCTS "${bench_generated}/git_commit.h"
  COMMAND ${CMAKE_COMMAND} "-DGIT=${TWEENLANE_GIT}" "-DSOURCE=${PROJECT_SOURCE_DIR}"
          "-DOUTPUT=${bench_generated}/git_commit.h" -P "${CMAKE_CURRENT_LIST_DIR}/bench_commit.cmake"
  VERBATIM)

add_library(tw_bench_lib STATIC
  bench_stats.cpp bench_json.cpp bench_gpu.cpp bench_pipe.cpp bench_quality.cpp timing.cpp vram.cpp)
add_dependencies(tw_bench_lib tw_git_commit)
target_include_directories(tw_bench_lib
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src
  PRIVATE "${bench_generated}")
target_link_libraries(tw_bench_lib
  PUBLIC tweenlane tw_common tw_reader tw_synth d3d12 dxgi pdh
  PRIVATE tweenlane_warnings)

add_executable(tw-bench bench_main.cpp)
target_link_libraries(tw-bench PRIVATE tw_bench_lib tweenlane_warnings)
