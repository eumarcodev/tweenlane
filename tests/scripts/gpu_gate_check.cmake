# Runs EXE with ARGS (separated by "|") and TWEENLANE_ALLOW_GPU=VALUE, or without it if VALUE is
# "unset", and wants the exit code WANT. ARGS never reach a GPU, even without the gate: an unknown
# case, or an output file that cannot be written. So a broken gate fails here and does no harm.
string(REPLACE "|" ";" args "${ARGS}")
if(VALUE STREQUAL "unset")
  unset(ENV{TWEENLANE_ALLOW_GPU})
else()
  set(ENV{TWEENLANE_ALLOW_GPU} "${VALUE}")
endif()
execute_process(COMMAND "${EXE}" ${args} RESULT_VARIABLE code ERROR_VARIABLE text
                OUTPUT_VARIABLE text TIMEOUT 30)
if(NOT code EQUAL "${WANT}")
  message(FATAL_ERROR "exit code ${code}, not ${WANT}: ${text}")
endif()
if(WANT EQUAL 23 AND NOT text MATCHES "TWEENLANE_ALLOW_GPU is not exactly 1")
  message(FATAL_ERROR "the message is missing: ${text}")
endif()
