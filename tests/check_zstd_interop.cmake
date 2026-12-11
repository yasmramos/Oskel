# Runs the two zstd interop fixtures through Python's `zstandard`: the module
# must produce frames the reference implementation decodes, and read the
# frames it produces. Skipped when the Python module is absent.
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
  message(STATUS "check_zstd_interop: Python3 is absent; skipping")
  return()
endif()
execute_process(
  COMMAND "${Python3_EXECUTABLE}" -c "import zstandard"
  RESULT_VARIABLE have)
if(NOT have EQUAL 0)
  message(STATUS "check_zstd_interop: the zstandard module is absent; skipping")
  return()
endif()
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${OSKEL_CHECK}" "${OSKEL_EXE}"
          "${OSKEL_OURS}" "${OSKEL_THEIRS}"
  RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "check_zstd_interop: the cross-check failed")
endif()
