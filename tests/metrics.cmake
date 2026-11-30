# The metrics tests need a Python with torch, torchvision, lpips, numpy and scipy installed
# (tools/metrics/requirements.txt) and the AlexNet weights already on disk (TORCH_HOME). They are
# registered only when a Python is given, as the CMake option or the environment variable.
set(TWEENLANE_METRICS_PYTHON "" CACHE FILEPATH
    "Python with the packages of tools/metrics/requirements.txt; enables the metrics tests")
set(TWEENLANE_METRICS_TORCH_HOME "" CACHE PATH
    "TORCH_HOME with the AlexNet weights (default: the TORCH_HOME environment variable)")
if(NOT TWEENLANE_METRICS_PYTHON AND DEFINED ENV{TWEENLANE_METRICS_PYTHON})
  set(TWEENLANE_METRICS_PYTHON "$ENV{TWEENLANE_METRICS_PYTHON}")
endif()
if(NOT TWEENLANE_METRICS_TORCH_HOME AND DEFINED ENV{TORCH_HOME})
  set(TWEENLANE_METRICS_TORCH_HOME "$ENV{TORCH_HOME}")
endif()

find_program(TW_METRICS_FFMPEG ffmpeg)
find_program(TW_METRICS_FFPROBE ffprobe)

if(TWEENLANE_METRICS_PYTHON AND EXISTS "${TWEENLANE_METRICS_PYTHON}"
   AND TW_METRICS_FFMPEG AND TW_METRICS_FFPROBE AND TARGET tw-synth)
  set(metrics_dir "${CMAKE_SOURCE_DIR}/tools/metrics")
  set(metrics_tmp "${CMAKE_CURRENT_BINARY_DIR}/metrics_tmp")
  file(MAKE_DIRECTORY "${metrics_tmp}")
  # The test processes find the weights only through TORCH_HOME and never download them.
  set(metrics_env "TW_SYNTH=$<TARGET_FILE:tw-synth>" "TW_METRICS_TMP=${metrics_tmp}"
      "TORCH_HOME=${TWEENLANE_METRICS_TORCH_HOME}" "PYTHONDONTWRITEBYTECODE=1"
      "TW_METRICS_REQUIRE=1")
  foreach(module IN ITEMS test_image_metrics test_stats test_video test_report test_lpips test_crosscheck
                           test_score)
    add_test(NAME metrics_${module}
             COMMAND "${TWEENLANE_METRICS_PYTHON}" -m unittest tests.${module}
             WORKING_DIRECTORY "${metrics_dir}")
    set_tests_properties(metrics_${module} PROPERTIES TIMEOUT 60 ENVIRONMENT "${metrics_env}")
  endforeach()
  add_test(NAME metrics_selfcheck
           COMMAND "${TWEENLANE_METRICS_PYTHON}" -m tw_metrics selfcheck
           WORKING_DIRECTORY "${metrics_dir}")
  set_tests_properties(metrics_selfcheck PROPERTIES TIMEOUT 60 ENVIRONMENT "${metrics_env}")
elseif(TWEENLANE_METRICS_PYTHON)
  message(STATUS "TWEENLANE_METRICS_PYTHON is set but a Python, ffmpeg, ffprobe or tw-synth is "
                 "missing: the metrics tests are not registered")
endif()
