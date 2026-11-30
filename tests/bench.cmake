add_executable(bench_test bench_test.cpp)
target_link_libraries(bench_test PRIVATE tw_bench_lib tweenlane_warnings)
add_test(NAME bench COMMAND bench_test)
set_tests_properties(bench PROPERTIES TIMEOUT 60)

# The calibration: run by hand on the real GPU, under tw-guard (see bench_calibration.py). ctest only
# sees that it works, on WARP.
set(bench_work_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
set(bench_work_header "${bench_work_dir}/bench_work_cs.h")
add_custom_command(
  OUTPUT "${bench_work_header}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${bench_work_dir}"
  COMMAND "${TWEENLANE_DXC}" -nologo -T cs_6_0 -E main -O3 -WX -Vn tw_bench_work_cs
          -Fh "${bench_work_header}" "${CMAKE_CURRENT_SOURCE_DIR}/bench_work.hlsl"
  DEPENDS bench_work.hlsl
  COMMENT "dxc bench_work.hlsl"
  VERBATIM)
add_executable(bench_calibration bench_calibration.cpp "${bench_work_header}")
target_include_directories(bench_calibration PRIVATE "${bench_work_dir}")
target_link_libraries(bench_calibration PRIVATE tw_bench_lib tweenlane_warnings)
add_test(NAME bench_calibration COMMAND bench_calibration 8 30 0.5 0.2
  "${CMAKE_CURRENT_BINARY_DIR}/bench_calibration_warp.json")
set_tests_properties(bench_calibration PROPERTIES TIMEOUT 60)

# These need Python, and the quality test needs ffmpeg as well.
find_program(TW_FFMPEG ffmpeg)
find_program(TW_FFPROBE ffprobe)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  set(bench_cases timing errors series heartbeat)
  if(TW_FFMPEG AND TW_FFPROBE)
    list(APPEND bench_cases quality)
  else()
    message(STATUS "ffmpeg or ffprobe not found: the bench_quality test is not registered")
  endif()
  foreach(case IN LISTS bench_cases)
    add_test(NAME bench_${case}
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/bench_runner_test.py" ${case}
        "${CMAKE_CURRENT_BINARY_DIR}/bench work/${case}" $<TARGET_FILE:tw-bench>
        $<TARGET_FILE:tw-guard> "${PROJECT_SOURCE_DIR}/tools/tw-bench/series.py" "${TW_FFMPEG}")
    # Serial: these tests keep a pace.
    set_tests_properties(bench_${case} PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
  endforeach()
else()
  message(STATUS "Python not found: the tests of tw-bench as a program are not registered")
endif()
