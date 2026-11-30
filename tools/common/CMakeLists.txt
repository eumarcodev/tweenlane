add_library(tw_common STATIC win_process.cpp sha256.cpp gpu_gate.cpp)
target_include_directories(tw_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(tw_common PRIVATE tweenlane_warnings bcrypt)
