# The decisions of run_hardware.py and series.py, with fake commands. ctest never runs a hardware case.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME run_hardware COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/run_hardware_test.py" "${CMAKE_CURRENT_BINARY_DIR}/run_hardware work")
  set_tests_properties(run_hardware PROPERTIES TIMEOUT 60)
endif()
