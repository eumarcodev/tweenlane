add_executable(version_test version_test.cpp)
target_link_libraries(version_test PRIVATE tweenlane tweenlane_warnings)
target_compile_definitions(version_test PRIVATE EXPECTED_VERSION="${PROJECT_VERSION}")
add_test(NAME version COMMAND version_test)
