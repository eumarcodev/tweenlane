add_executable(reader_helper reader_helper.cpp)
target_link_libraries(reader_helper PRIVATE tweenlane_warnings)

add_executable(reader_test reader_test.cpp)
target_link_libraries(reader_test PRIVATE tw_reader tweenlane_warnings)
add_dependencies(reader_test reader_helper)
add_test(NAME reader COMMAND reader_test $<TARGET_FILE:reader_helper>)
set_tests_properties(reader PROPERTIES TIMEOUT 60)

# The test with the real ffmpeg exists only if both programs are found now.
find_program(TW_FFMPEG ffmpeg)
find_program(TW_FFPROBE ffprobe)
if(TW_FFMPEG AND TW_FFPROBE)
  add_test(NAME reader_ffmpeg
           COMMAND reader_test --ffmpeg "${TW_FFMPEG}" "${TW_FFPROBE}"
                   "$<TARGET_FILE_DIR:reader_test>/reader_ffmpeg")
  set_tests_properties(reader_ffmpeg PROPERTIES TIMEOUT 60)
else()
  message(STATUS "ffmpeg or ffprobe not found: the reader_ffmpeg test is not registered")
endif()
