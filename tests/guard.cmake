add_executable(guard_test guard_test.cpp)
target_link_libraries(guard_test PRIVATE tw_guard_decision tweenlane_warnings)
add_test(NAME guard COMMAND guard_test)

add_executable(guard_victim guard_victim.cpp)
target_link_libraries(guard_victim PRIVATE tw_common tweenlane_warnings)

add_executable(guard_process_test guard_process_test.cpp)
target_link_libraries(guard_process_test PRIVATE tw_common tweenlane_warnings)
foreach(case IN ITEMS abort refused unreadable job_limit hang guard_killed kill_failed exit_code arguments)
  set(work_dir "${CMAKE_CURRENT_BINARY_DIR}/guard work/${case}")
  file(MAKE_DIRECTORY "${work_dir}")
  add_test(NAME guard_${case} COMMAND guard_process_test ${case}
    $<TARGET_FILE:tw-guard> $<TARGET_FILE:guard_victim>)
  # Serial: these tests measure time.
  set_tests_properties(guard_${case} PROPERTIES
    WORKING_DIRECTORY "${work_dir}" TIMEOUT 60 RUN_SERIAL TRUE)
endforeach()
