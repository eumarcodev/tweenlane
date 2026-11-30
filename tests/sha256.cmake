add_executable(sha256_test sha256_test.cpp)
target_link_libraries(sha256_test PRIVATE tw_common tweenlane_warnings)
add_test(NAME sha256 COMMAND sha256_test)
set_tests_properties(sha256 PROPERTIES TIMEOUT 60)
