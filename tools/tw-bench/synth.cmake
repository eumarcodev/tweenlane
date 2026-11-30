# Deterministic synthetic video generator: library (used by the tests) and the tw-synth program.
add_library(tw_synth STATIC synth.cpp synth_run.cpp synth_sha256.cpp)
target_include_directories(tw_synth PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(tw_synth PUBLIC tw_common PRIVATE tweenlane_warnings bcrypt psapi)

add_executable(tw-synth synth_main.cpp)
target_link_libraries(tw-synth PRIVATE tw_synth tweenlane_warnings)
