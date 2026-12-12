# Runs the two zip interop fixtures through Python's `zipfile`: the module
# must produce archives the reference implementation reads, and read the
# archives it produces. Skipped when Python is absent.
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
  message(STATUS "check_zip_interop: Python3 is absent; skipping")
  return()
endif()
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${OSKEL_CHECK}" "${OSKEL_EXE}"
          "${OSKEL_OURS}" "${OSKEL_THEIRS}"
  RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "check_zip_interop: the cross-check failed")
endif()
