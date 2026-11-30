add_library(tw_reader STATIC reader.cpp reader_sha256.cpp)
target_include_directories(tw_reader PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(tw_reader PUBLIC tw_common bcrypt PRIVATE tweenlane_warnings)

add_executable(tw-read reader_main.cpp)
target_link_libraries(tw-read PRIVATE tw_reader tweenlane_warnings)
