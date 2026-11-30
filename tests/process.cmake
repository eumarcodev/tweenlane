add_executable(process_test process_test.cpp)
target_link_libraries(process_test PRIVATE tw_common tweenlane_warnings shell32)
add_test(NAME process COMMAND process_test)
