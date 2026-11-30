# Every tests/*.cmake file registers its own tests, so a new test needs no edit here.
file(GLOB test_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cmake")
list(SORT test_files)
foreach(test_file IN LISTS test_files)
  include("${test_file}")
endforeach()
