# Shared by several pull requests: each part lives in its own file and defines its own targets.
foreach(part IN ITEMS synth reader bench)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${part}.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/${part}.cmake")
  endif()
endforeach()
