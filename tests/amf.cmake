add_executable(amf_alignment_test amf_alignment_test.cpp)
target_link_libraries(amf_alignment_test PRIVATE tw_bench_lib tweenlane_warnings)
# The other cases need an AMD GPU: only with run_hardware.py, one process for each.
add_test(NAME amf_unsupported COMMAND amf_alignment_test unsupported)
set_tests_properties(amf_unsupported PROPERTIES TIMEOUT 60)

# Which runtimes stay loaded, with fake ones.
foreach(kind IN ITEMS good old failing)
  add_library(amf_fake_${kind} MODULE amf_fake_runtime.cpp)
  target_include_directories(amf_fake_${kind} SYSTEM PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/amf/amf/public/include)
  target_link_libraries(amf_fake_${kind} PRIVATE tweenlane_warnings)
endforeach()
target_compile_definitions(amf_fake_good PRIVATE FAKE_VERSION=AMF_FULL_VERSION FAKE_RESULT=AMF_OK)
target_compile_definitions(amf_fake_old PRIVATE FAKE_VERSION=1 FAKE_RESULT=AMF_OK)
target_compile_definitions(amf_fake_failing PRIVATE FAKE_VERSION=AMF_FULL_VERSION FAKE_RESULT=AMF_FAIL)
add_executable(amf_runtime_test amf_runtime_test.cpp)
target_link_libraries(amf_runtime_test PRIVATE tw_bench_lib tweenlane_warnings)
add_test(NAME amf_runtime COMMAND amf_runtime_test $<SHELL_PATH:$<TARGET_FILE:amf_fake_good>>
  $<SHELL_PATH:$<TARGET_FILE:amf_fake_old>> $<SHELL_PATH:$<TARGET_FILE:amf_fake_failing>>)
set_tests_properties(amf_runtime PROPERTIES TIMEOUT 60)

# How it judges a picture, on synthetic ones. No GPU.
add_executable(alignment_judge_test alignment_judge_test.cpp)
target_link_libraries(alignment_judge_test PRIVATE tweenlane_warnings)
add_test(NAME alignment_judge COMMAND alignment_judge_test)
set_tests_properties(alignment_judge PROPERTIES TIMEOUT 60)

# The pictures of the survey, and how sure the estimate of a shift is on them. No GPU.
add_executable(alignment_survey_test alignment_survey_test.cpp)
target_link_libraries(alignment_survey_test PRIVATE tweenlane tweenlane_warnings)
foreach(what IN ITEMS pictures noise8 noise12 noise16 noise5 blocks gradient sum)
  add_test(NAME alignment_survey_${what} COMMAND alignment_survey_test ${what})
  set_tests_properties(alignment_survey_${what} PROPERTIES TIMEOUT 60)
endforeach()
