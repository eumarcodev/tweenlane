add_executable(synth_test synth_test.cpp)
target_link_libraries(synth_test PRIVATE tw_synth tweenlane_warnings)
add_test(NAME synth COMMAND synth_test $<TARGET_FILE:tw-synth>)
set_tests_properties(synth PROPERTIES TIMEOUT 60)
