# The FRC engine with a fake component, always on WARP: there is no hardware case here.
add_executable(frc_model_test frc_model_test.cpp)
target_include_directories(frc_model_test SYSTEM PRIVATE
  ${PROJECT_SOURCE_DIR}/third_party/amf/amf/public/include)
target_link_libraries(frc_model_test PRIVATE tw_bench_lib tweenlane_warnings)
foreach(case IN ITEMS model table direct eof lost lost_idle lost_end lost_create late texture unkind trace rescue beat)
  add_test(NAME frc_${case} COMMAND frc_model_test ${case})
  set_tests_properties(frc_${case} PROPERTIES TIMEOUT 60)
endforeach()