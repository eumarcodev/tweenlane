add_executable(gpu_gate_test gpu_gate_test.cpp)
target_link_libraries(gpu_gate_test PRIVATE tw_common tweenlane_warnings)
add_test(NAME gpu_gate COMMAND gpu_gate_test)

# Every program that can reach a real GPU. `other` is what it answers when the gate lets it through,
# with arguments that never get as far as a device.
function(tw_gate_test exe args other)
  foreach(value IN ITEMS unset 0 11 true)
    add_test(NAME gpu_gate_${exe}_${value} COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:${exe}>
      "-DARGS=${args}" -DVALUE=${value} -DWANT=23
      -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/gpu_gate_check.cmake")
  endforeach()
  add_test(NAME gpu_gate_${exe}_allowed COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:${exe}>
    "-DARGS=${args}" -DVALUE=1 -DWANT=${other}
    -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/gpu_gate_check.cmake")
endfunction()
tw_gate_test(core_gpu_test "no_such_case|--adapter|hardware" 2)
tw_gate_test(engines_gpu_test "no_such_case|--adapter|hardware" 2)
tw_gate_test(amf_alignment_test "no_such_case|--adapter|hardware" 2)
# A folder cannot be the result file. The hardware adapter is the default of tw-bench.
set(bench_args "timing|--engine|hold|--format|rgba8|--width|64|--height|64|--rate|30|--seconds|1")
tw_gate_test(tw-bench "${bench_args}|--out|${CMAKE_CURRENT_BINARY_DIR}" 1)
tw_gate_test(bench_calibration
  "no_number|30|1|1|${CMAKE_CURRENT_BINARY_DIR}|--adapter|hardware" 2)
