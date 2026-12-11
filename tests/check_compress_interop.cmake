# Runs the encoder fixture and decodes its streams with Python's gzip/zlib.
# Our own decoder shares the encoder's assumptions, so only an independent
# implementation catches a bitstream that round-trips locally but is invalid.
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
  message(STATUS "check_compress_interop: Python3 is absent; skipping")
  return()
endif()

execute_process(
  COMMAND "${OSKEL_EXE}" "${OSKEL_SCRIPT}"
  OUTPUT_VARIABLE output
  RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "check_compress_interop: the fixture exited ${status}")
endif()

file(WRITE "${WORK_DIR}/compress_interop.txt" "${output}")
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${OSKEL_CHECK}" "${WORK_DIR}/compress_interop.txt"
  RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "check_compress_interop: Python rejected the streams")
endif()
