add_executable(engines_gpu_test engines_gpu_test.cpp)
target_include_directories(engines_gpu_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(engines_gpu_test PRIVATE
  tweenlane tw_common tweenlane_warnings d3d12 dxgi dxguid)

# On WARP. The real GPU (`--adapter hardware`) is only used by hand, under tw-guard; so are the
# 3840x2160 cases (uhd_*) and the paced runs (pace_*).
foreach(case IN ITEMS debug_layer open hold_rgba8 hold_nv12
        blend_rgba8_64x64 blend_rgba8_66x34 blend_rgba8_33x17 blend_rgba8_320x180
        blend_rgba8_1919x1079 blend_nv12_64x64 blend_nv12_66x34 blend_nv12_320x180
        all_pairs_rgba8 all_pairs_nv12 rotation_rgba8 rotation_nv12 two_sessions)
  add_test(NAME engines_gpu_${case} COMMAND engines_gpu_test ${case})
  set_tests_properties(engines_gpu_${case} PROPERTIES TIMEOUT 60)
endforeach()
