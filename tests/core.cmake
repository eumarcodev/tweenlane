enable_language(C)  # only for the test that compiles the public header as C

add_executable(core_header_test core_header_test.c)
target_link_libraries(core_header_test PRIVATE tweenlane tweenlane_warnings)
add_test(NAME core_header COMMAND core_header_test)

add_executable(core_schedule_test core_schedule_test.cpp)
target_include_directories(core_schedule_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(core_schedule_test PRIVATE tweenlane tweenlane_warnings)
add_test(NAME core_schedule COMMAND core_schedule_test)
set_tests_properties(core_schedule PROPERTIES TIMEOUT 60)

# On WARP. The real GPU (`--adapter hardware`) is only used by hand, under tw-guard.
add_executable(core_gpu_test core_gpu_test.cpp)
target_include_directories(core_gpu_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(core_gpu_test PRIVATE
  tweenlane tw_common tweenlane_warnings d3d12 dxgi dxguid)
foreach(case IN ITEMS debug_layer setup content_rgba8 content_nv12 late_fence release_fence gpu_time give_back busy
        late rules close_timeout close_consumer two_sessions engine lost
        external_rgba8 external_nv12 external_gates external_fences external_hold external_failure
        external_close external_lost)
  add_test(NAME core_gpu_${case} COMMAND core_gpu_test ${case})
  set_tests_properties(core_gpu_${case} PROPERTIES TIMEOUT 60)
endforeach()
