add_library(tw_common STATIC process.cpp)
target_include_directories(tw_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(tw_common PRIVATE tweenlane_warnings)
